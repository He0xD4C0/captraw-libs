// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/dcp_metadata.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(                                                        \
                stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);     \
        }                                                                       \
    } while (false)

} // namespace

// The smoke test builds its own TIFF/DCP fixtures byte by byte. The small
// builder below lives in this translation unit only and is not production code.

namespace {

constexpr std::uint16_t kTagUniqueCameraModel = 50708;
constexpr std::uint16_t kTagColorMatrix1 = 50721;
constexpr std::uint16_t kTagColorMatrix2 = 50722;
constexpr std::uint16_t kTagCalibrationIlluminant1 = 50778;
constexpr std::uint16_t kTagCalibrationIlluminant2 = 50779;
constexpr std::uint16_t kTagProfileName = 50936;
constexpr std::uint16_t kTagHueSatMapDims = 50937;
constexpr std::uint16_t kTagHueSatMapData1 = 50938;
constexpr std::uint16_t kTagHueSatMapData2 = 50939;
constexpr std::uint16_t kTagProfileToneCurve = 50940;
constexpr std::uint16_t kTagProfileEmbedPolicy = 50941;
constexpr std::uint16_t kTagProfileCopyright = 50942;
constexpr std::uint16_t kTagForwardMatrix1 = 50964;
constexpr std::uint16_t kTagForwardMatrix2 = 50965;
constexpr std::uint16_t kTagLookTableDims = 50981;
constexpr std::uint16_t kTagLookTableData = 50982;
constexpr std::uint16_t kTagHueSatMapEncoding = 51107;
constexpr std::uint16_t kTagLookTableEncoding = 51108;
constexpr std::uint16_t kTagBaselineExposureOffset = 51109;

// Real DNG IFD0 structural/raw tags that are not DCP tags parsed by this slice.
constexpr std::uint16_t kTagDngVersion = 50706;
constexpr std::uint16_t kTagDngBackwardVersion = 50707;
constexpr std::uint16_t kTagCfaPlaneColor = 50710;
constexpr std::uint16_t kTagBlackLevelRepeatDim = 50713;
constexpr std::uint16_t kTagBlackLevel = 50714;
constexpr std::uint16_t kTagAsShotNeutral = 50728;

constexpr std::uint16_t kTypeByte = 1;
constexpr std::uint16_t kTypeAscii = 2;
constexpr std::uint16_t kTypeShort = 3;
constexpr std::uint16_t kTypeLong = 4;
constexpr std::uint16_t kTypeSrational = 10;
constexpr std::uint16_t kTypeFloat = 11;

const std::uint16_t kAllKnownTags[] = {
    kTagUniqueCameraModel,     kTagColorMatrix1,
    kTagColorMatrix2,          kTagCalibrationIlluminant1,
    kTagCalibrationIlluminant2, kTagProfileName,
    kTagHueSatMapDims,         kTagHueSatMapData1,
    kTagHueSatMapData2,        kTagProfileToneCurve,
    kTagProfileEmbedPolicy,    kTagProfileCopyright,
    kTagForwardMatrix1,        kTagForwardMatrix2,
    kTagLookTableDims,         kTagLookTableData,
    kTagHueSatMapEncoding,     kTagLookTableEncoding,
    kTagBaselineExposureOffset,
};

void appendU16(std::vector<std::uint8_t>& out, std::uint16_t value,
               bool big_endian)
{
    if (big_endian) {
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    } else {
        out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    }
}

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value,
               bool big_endian)
{
    if (big_endian) {
        out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    } else {
        out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
    }
}

void appendI32(std::vector<std::uint8_t>& out, std::int32_t value,
               bool big_endian)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    appendU32(out, bits, big_endian);
}

void appendF32(std::vector<std::uint8_t>& out, float value, bool big_endian)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    appendU32(out, bits, big_endian);
}

void storeU16(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint16_t value, bool big_endian)
{
    std::vector<std::uint8_t> encoded;
    appendU16(encoded, value, big_endian);
    std::copy(encoded.begin(), encoded.end(), bytes.begin() +
                                                 static_cast<std::ptrdiff_t>(offset));
}

void storeU32(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint32_t value, bool big_endian)
{
    std::vector<std::uint8_t> encoded;
    appendU32(encoded, value, big_endian);
    std::copy(encoded.begin(), encoded.end(), bytes.begin() +
                                                 static_cast<std::ptrdiff_t>(offset));
}

std::uint16_t loadU16(const std::vector<std::uint8_t>& bytes,
                      std::size_t offset, bool big_endian)
{
    if (big_endian) {
        return static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(bytes[offset]) << 8) |
            static_cast<std::uint16_t>(bytes[offset + 1]));
    }
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[offset]) |
        static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(bytes[offset + 1]) << 8));
}

std::uint32_t loadU32(const std::vector<std::uint8_t>& bytes,
                      std::size_t offset, bool big_endian)
{
    if (big_endian) {
        return (static_cast<std::uint32_t>(bytes[offset]) << 24) |
               (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
               (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) |
               static_cast<std::uint32_t>(bytes[offset + 3]);
    }
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

struct RawTag {
    std::uint16_t tag = 0;
    std::uint16_t type = 0;
    std::uint32_t count = 0;
    std::vector<std::uint8_t> value;
    bool use_custom_value_field = false;
    std::uint32_t custom_value_field = 0;
};

class DcpBuilder {
public:
    explicit DcpBuilder(bool big_endian) : big_endian_(big_endian) {}

    bool bigEndian() const noexcept { return big_endian_; }

    void addTag(RawTag tag) { tags_.push_back(std::move(tag)); }

    const std::vector<RawTag>& tags() const noexcept { return tags_; }

    std::vector<std::uint8_t> build() const
    {
        const std::size_t entry_count = tags_.size();
        const std::size_t directory_end =
            8u + 2u + entry_count * 12u + 4u;
        // Align the value area to four bytes, like ordinary TIFF writers.
        const std::size_t data_start = (directory_end + 3u) & ~std::size_t(3u);

        std::vector<std::uint8_t> payload;
        std::vector<std::uint8_t> out;
        out.reserve(data_start + 4096u);

        out.push_back(static_cast<std::uint8_t>(big_endian_ ? 'M' : 'I'));
        out.push_back(static_cast<std::uint8_t>(big_endian_ ? 'M' : 'I'));
        appendU16(out, 42u, big_endian_);
        appendU32(out, 8u, big_endian_);
        appendU16(out, static_cast<std::uint16_t>(entry_count), big_endian_);

        for (const RawTag& tag : tags_) {
            appendU16(out, tag.tag, big_endian_);
            appendU16(out, tag.type, big_endian_);
            appendU32(out, tag.count, big_endian_);
            if (tag.use_custom_value_field) {
                appendU32(out, tag.custom_value_field, big_endian_);
            } else if (tag.value.size() <= 4u) {
                std::vector<std::uint8_t> field(4u, 0u);
                std::copy(tag.value.begin(), tag.value.end(), field.begin());
                out.insert(out.end(), field.begin(), field.end());
            } else {
                const std::size_t offset = data_start + payload.size();
                appendU32(out, static_cast<std::uint32_t>(offset), big_endian_);
                payload.insert(payload.end(), tag.value.begin(), tag.value.end());
            }
        }
        appendU32(out, 0u, big_endian_); // no next IFD
        while (out.size() < data_start) {
            out.push_back(0u);
        }
        out.insert(out.end(), payload.begin(), payload.end());
        return out;
    }

private:
    bool big_endian_;
    std::vector<RawTag> tags_;
};

std::size_t findTagIndex(const DcpBuilder& builder, std::uint16_t tag)
{
    const std::vector<RawTag>& tags = builder.tags();
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].tag == tag) {
            return i;
        }
    }
    return tags.size();
}

std::size_t entryOffset(std::size_t tag_index)
{
    // 8-byte TIFF header + 2-byte IFD entry count + index * 12.
    return 10u + tag_index * 12u;
}

std::vector<std::uint8_t> encodeFloats(const std::vector<float>& values,
                                       bool big_endian)
{
    std::vector<std::uint8_t> bytes;
    for (float value : values) {
        appendF32(bytes, value, big_endian);
    }
    return bytes;
}

RawTag makeFloatsTag(std::uint16_t tag, const std::vector<float>& values,
                     bool big_endian = false)
{
    RawTag raw;
    raw.tag = tag;
    raw.type = kTypeFloat;
    raw.count = static_cast<std::uint32_t>(values.size());
    raw.value = encodeFloats(values, big_endian);
    return raw;
}

RawTag makeByteTag(std::uint16_t tag, std::vector<std::uint8_t> value)
{
    RawTag raw;
    raw.tag = tag;
    raw.type = kTypeByte;
    raw.count = static_cast<std::uint32_t>(value.size());
    raw.value = std::move(value);
    return raw;
}

RawTag makeUnknownCustom(std::uint16_t tag, std::uint16_t type,
                         std::uint32_t count, std::uint32_t value_field)
{
    RawTag raw;
    raw.tag = tag;
    raw.type = type;
    raw.count = count;
    raw.use_custom_value_field = true;
    raw.custom_value_field = value_field;
    return raw;
}

void addAscii(DcpBuilder& builder, std::uint16_t tag, const std::string& text,
              bool with_nul = true)
{
    RawTag raw;
    raw.tag = tag;
    raw.type = kTypeAscii;
    raw.value.assign(text.begin(), text.end());
    if (with_nul) {
        raw.value.push_back(0u);
    }
    raw.count = static_cast<std::uint32_t>(raw.value.size());
    builder.addTag(std::move(raw));
}

void addShort(DcpBuilder& builder, std::uint16_t tag, std::uint16_t value)
{
    RawTag raw;
    raw.tag = tag;
    raw.type = kTypeShort;
    raw.count = 1u;
    appendU16(raw.value, value, builder.bigEndian());
    builder.addTag(std::move(raw));
}

void addLong(DcpBuilder& builder, std::uint16_t tag, std::uint32_t value)
{
    RawTag raw;
    raw.tag = tag;
    raw.type = kTypeLong;
    raw.count = 1u;
    appendU32(raw.value, value, builder.bigEndian());
    builder.addTag(std::move(raw));
}

void addLongs(DcpBuilder& builder, std::uint16_t tag,
              const std::vector<std::uint32_t>& values)
{
    RawTag raw;
    raw.tag = tag;
    raw.type = kTypeLong;
    raw.count = static_cast<std::uint32_t>(values.size());
    for (std::uint32_t value : values) {
        appendU32(raw.value, value, builder.bigEndian());
    }
    builder.addTag(std::move(raw));
}

using Rational = std::pair<std::int32_t, std::int32_t>;

void addRationals(DcpBuilder& builder, std::uint16_t tag,
                  const std::vector<Rational>& values)
{
    RawTag raw;
    raw.tag = tag;
    raw.type = kTypeSrational;
    raw.count = static_cast<std::uint32_t>(values.size());
    for (const Rational& value : values) {
        appendI32(raw.value, value.first, builder.bigEndian());
        appendI32(raw.value, value.second, builder.bigEndian());
    }
    builder.addTag(std::move(raw));
}

void addFloats(DcpBuilder& builder, std::uint16_t tag,
               const std::vector<float>& values)
{
    builder.addTag(makeFloatsTag(tag, values, builder.bigEndian()));
}

std::vector<Rational> colorMatrix1Spec()
{
    return {
        {1, 1},    {-1, 2},  {0, 5},    {3, 10}, {2, 1},
        {4, 1},    {-5, 7},  {6, 1},    {100, 10000},
    };
}

// Minimal DNG IFD0 with real DNGVersion/DNGBackwardVersion tags plus the DCP
// subset that DCPProfile reads from a .dng file (ColorMatrix1, illuminant 1,
// UniqueCameraModel, ProfileName).
void addDngScaffold(DcpBuilder& builder)
{
    builder.addTag(makeByteTag(kTagDngVersion, {1u, 4u, 0u, 0u}));
    builder.addTag(makeByteTag(kTagDngBackwardVersion, {1u, 1u, 0u, 0u}));
    addAscii(builder, kTagUniqueCameraModel, "CaptRAW DNG Camera");
    addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
    addShort(builder, kTagCalibrationIlluminant1, 21u);
    addAscii(builder, kTagProfileName, "CaptRAW Embedded DNG Profile");
}

DcpBuilder buildDngIfd0(bool big_endian)
{
    DcpBuilder builder(big_endian);
    addDngScaffold(builder);
    // Additional non-DCP DNG tags, both inline and offset-stored values.
    builder.addTag(makeByteTag(kTagCfaPlaneColor, {0u, 1u, 2u}));
    builder.addTag(makeByteTag(kTagBlackLevelRepeatDim, {1u, 1u}));
    addLongs(builder, kTagBlackLevel, {512u, 512u, 512u, 512u});
    addRationals(builder, kTagAsShotNeutral, {{1, 2}, {1, 2}, {1, 2}});
    // Unparsed tags with a huge count / unknown type / out-of-buffer offset:
    // the reader must skip their bytes without touching the value field.
    builder.addTag(makeUnknownCustom(65000u, 0xFFFFu, 0xFFFFFFFFu,
                                     0xFFFFFFFFu));
    // Count 4096 FLOATs (16 KiB); the test moves this offset just past EOF.
    builder.addTag(makeUnknownCustom(65002u, kTypeFloat, 4096u, 0xFFFFFFF0u));
    builder.addTag(makeUnknownCustom(50932u, kTypeAscii, 0x00100000u,
                                     0xFFFFFFF0u));
    return builder;
}

std::vector<Rational> colorMatrix2Spec()
{
    return {
        {2, 1},  {1, 4},  {1, 8},  {-3, 2}, {5, 1},
        {1, 10}, {2, 3},  {7, 2},  {-1, 8},
    };
}

std::vector<Rational> forwardMatrix1Spec()
{
    return {
        {1, 1},   {1, 10}, {-1, 5}, {3, 10}, {1, 1},
        {1, 20},  {-1, 7}, {1, 8},  {1, 1},
    };
}

std::vector<Rational> forwardMatrix2Spec()
{
    return {
        {9, 10}, {0, 1},  {1, 4},  {1, 5},  {11, 10},
        {0, 1},  {-1, 20}, {1, 5},  {1, 1},
    };
}

captraw::dcp::DcpMatrix3 expectedMatrix(const std::vector<Rational>& values)
{
    captraw::dcp::DcpMatrix3 matrix;
    for (std::size_t i = 0; i < 9u; ++i) {
        matrix.values[i] = static_cast<double>(values[i].first) /
                           static_cast<double>(values[i].second);
    }
    return matrix;
}

std::vector<captraw::dcp::HsbModify> makeHsbExpected(std::size_t count,
                                                    float hue_base)
{
    std::vector<captraw::dcp::HsbModify> table;
    table.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const float index = static_cast<float>(i);
        captraw::dcp::HsbModify modify;
        modify.hue_shift = hue_base + index * 0.5f;
        modify.sat_scale = 1.0f + index * 0.25f;
        modify.val_scale = 2.0f - index * 0.125f;
        table.push_back(modify);
    }
    return table;
}

std::vector<float> flattenHsb(
    const std::vector<captraw::dcp::HsbModify>& table)
{
    std::vector<float> values;
    values.reserve(table.size() * 3u);
    for (const captraw::dcp::HsbModify& modify : table) {
        values.push_back(modify.hue_shift);
        values.push_back(modify.sat_scale);
        values.push_back(modify.val_scale);
    }
    return values;
}

std::vector<float> fullCurveFloats()
{
    return {0.0f, 0.0f, 0.25f, 0.125f, 0.5f, 0.5f, 1.0f, 1.0f};
}

DcpBuilder buildMinimal(bool big_endian)
{
    DcpBuilder builder(big_endian);
    addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
    return builder;
}

DcpBuilder buildFull(bool big_endian, bool with_encodings = true)
{
    DcpBuilder builder(big_endian);
    // Malformed unknown tags are deliberately placed among the DCP tags.
    builder.addTag(makeUnknownCustom(65000u, 0xFFFFu, 0xFFFFFFFFu,
                                     0xFFFFFFFFu));
    addAscii(builder, kTagUniqueCameraModel, "CaptRAW Test Camera");
    addAscii(builder, kTagProfileName, "CaptRAW Full Profile");
    // 50932 is an unrelated DNG tag for this parser: bad-looking fields are
    // ignored along with its value.
    builder.addTag(makeUnknownCustom(50932u, kTypeAscii, 0xFFFFu, 0xFFFFFFF0u));
    addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
    addShort(builder, kTagCalibrationIlluminant1, 21u);
    addAscii(builder, kTagProfileCopyright,
             "Copyright (c) CaptRAW Test Authors");
    addLong(builder, kTagProfileEmbedPolicy, 3u);
    addRationals(builder, kTagColorMatrix2, colorMatrix2Spec());
    addShort(builder, kTagCalibrationIlluminant2, 17u);
    addLongs(builder, kTagHueSatMapDims, {3u, 2u, 2u});
    // Put Data2 before Data1 to exercise tag-order independence.
    addFloats(builder, kTagHueSatMapData2,
              flattenHsb(makeHsbExpected(12u, 1.5f)));
    addFloats(builder, kTagHueSatMapData1,
              flattenHsb(makeHsbExpected(12u, 0.5f)));
    builder.addTag(makeUnknownCustom(51110u, kTypeLong, 1u, 0u));
    if (with_encodings) {
        addLong(builder, kTagHueSatMapEncoding, 1u);
    }
    addRationals(builder, kTagForwardMatrix1, forwardMatrix1Spec());
    addRationals(builder, kTagForwardMatrix2, forwardMatrix2Spec());
    addFloats(builder, kTagProfileToneCurve, fullCurveFloats());
    addLongs(builder, kTagLookTableDims, {2u, 2u, 2u});
    addFloats(builder, kTagLookTableData,
              flattenHsb(makeHsbExpected(8u, 0.25f)));
    if (with_encodings) {
        addLong(builder, kTagLookTableEncoding, 0u);
    }
    addRationals(builder, kTagBaselineExposureOffset, {{-1, 2}});
    // A duplicate unknown tag is allowed; it is never validated or stored.
    builder.addTag(makeUnknownCustom(65000u, 0u, 0u, 0u));
    return builder;
}

void checkOk(const captraw::dcp::DcpParseResult& result,
             const std::string& label)
{
    ++g_checks;
    if (!result.ok() || result.status != captraw::dcp::DcpParseStatus::Ok ||
        !result.error.empty()) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s: expected Ok, got status=%d (%s) error='%s'\n",
                     label.c_str(), static_cast<int>(result.status),
                     captraw::dcp::dcpParseStatusMessage(result.status),
                     result.error.c_str());
    }
}

void checkRejected(const captraw::dcp::DcpParseResult& result,
                   captraw::dcp::DcpParseStatus expected,
                   const std::string& label)
{
    ++g_checks;
    if (result.status != expected || result.ok() || result.error.empty()) {
        ++g_failures;
        std::fprintf(
            stderr,
            "FAIL %s: expected status=%d (%s), got status=%d (%s) error='%s'\n",
            label.c_str(), static_cast<int>(expected),
            captraw::dcp::dcpParseStatusMessage(expected),
            static_cast<int>(result.status),
            captraw::dcp::dcpParseStatusMessage(result.status),
            result.error.c_str());
    }
}

captraw::dcp::DcpParseResult parseWithExtras(
    const std::vector<RawTag>& extras, bool big_endian = false)
{
    DcpBuilder builder(big_endian);
    addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
    for (const RawTag& extra : extras) {
        builder.addTag(extra);
    }
    const std::vector<std::uint8_t> bytes = builder.build();
    return captraw::dcp::parseDcpMetadata(bytes.data(), bytes.size());
}

captraw::dcp::DcpParseResult parseWithExtra(const RawTag& extra,
                                          bool big_endian = false)
{
    return parseWithExtras(std::vector<RawTag>{extra}, big_endian);
}

void testStatusMessages()
{
    using captraw::dcp::DcpParseStatus;
    const DcpParseStatus statuses[] = {
        DcpParseStatus::Ok,
        DcpParseStatus::InvalidArgument,
        DcpParseStatus::InvalidHeader,
        DcpParseStatus::InvalidIfd,
        DcpParseStatus::DuplicateTag,
        DcpParseStatus::InvalidTagType,
        DcpParseStatus::InvalidTagCount,
        DcpParseStatus::TagValueOutOfBounds,
        DcpParseStatus::InvalidTagValue,
        DcpParseStatus::MissingRequiredTag,
    };
    for (DcpParseStatus status : statuses) {
        const char* message = captraw::dcp::dcpParseStatusMessage(status);
        CHECK(message != nullptr);
        CHECK(message != nullptr && message[0] != '\0');
    }
    const char* unknown = captraw::dcp::dcpParseStatusMessage(
        static_cast<DcpParseStatus>(9999));
    CHECK(unknown != nullptr && unknown[0] != '\0');
}

void testInputAndHeaderRejection()
{
    using captraw::dcp::DcpParseResult;
    using captraw::dcp::DcpParseStatus;
    using captraw::dcp::parseDcpMetadata;

    const DcpParseResult null_zero = parseDcpMetadata(nullptr, 0u);
    checkRejected(null_zero, DcpParseStatus::InvalidArgument, "null/0 input");
    CHECK(!null_zero.metadata.profile_name.has_value());
    checkRejected(parseDcpMetadata(nullptr, 16u),
                  DcpParseStatus::InvalidArgument, "null/16 input");

    std::uint8_t dummy = 0;
    checkRejected(parseDcpMetadata(&dummy, 0u), DcpParseStatus::InvalidHeader,
                  "non-null/0 input");

    const DcpBuilder minimal_le = buildMinimal(false);
    const std::vector<std::uint8_t> valid_le = minimal_le.build();
    const DcpBuilder minimal_be = buildMinimal(true);
    const std::vector<std::uint8_t> valid_be = minimal_be.build();

    for (std::size_t length = 0; length < 8u; ++length) {
        checkRejected(parseDcpMetadata(valid_le.data(), length),
                      DcpParseStatus::InvalidHeader,
                      "truncated TIFF header at " + std::to_string(length));
    }

    for (char bad0 : {'X', 'I', 'M'}) {
        for (char bad1 : {'X', 'M', 'I'}) {
            if ((bad0 == 'I' && bad1 == 'I') ||
                (bad0 == 'M' && bad1 == 'M')) {
                continue;
            }
            std::vector<std::uint8_t> bytes = valid_le;
            bytes[0] = static_cast<std::uint8_t>(bad0);
            bytes[1] = static_cast<std::uint8_t>(bad1);
            checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                          DcpParseStatus::InvalidHeader,
                          std::string("bad byte order ") + bad0 + bad1);
        }
    }

    {
        std::vector<std::uint8_t> bytes = valid_le;
        storeU16(bytes, 2u, 43u, false);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidHeader, "LE magic 43");
        storeU16(bytes, 2u, 0u, false);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidHeader, "LE magic 0");
        storeU16(bytes, 2u, 41u, false);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidHeader, "LE magic 41");
        storeU16(bytes, 2u, 0x4352u, false);
        checkOk(parseDcpMetadata(bytes.data(), bytes.size()),
                "RawTherapee/ART RC magic 0x4352 accepted (little-endian)");
    }
    {
        std::vector<std::uint8_t> bytes = valid_be;
        storeU16(bytes, 2u, 43u, true);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidHeader, "BE magic 43");
        storeU16(bytes, 2u, 0x4352u, true);
        checkOk(parseDcpMetadata(bytes.data(), bytes.size()),
                "RawTherapee/ART RC magic 0x4352 accepted (big-endian)");
        CHECK(loadU32(valid_be, 4u, true) == 8u);
    }

    const std::uint32_t bad_offsets[] = {
        0u,
        4u,
        7u,
        static_cast<std::uint32_t>(valid_le.size() - 1u),
        static_cast<std::uint32_t>(valid_le.size()),
        0xFFFFFFFFu,
    };
    for (std::uint32_t offset : bad_offsets) {
        std::vector<std::uint8_t> bytes = valid_le;
        storeU32(bytes, 4u, offset, false);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidIfd,
                      "bad IFD0 offset " + std::to_string(offset));
    }

    {
        std::vector<std::uint8_t> bytes = valid_le;
        storeU16(bytes, 8u, 0u, false);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidIfd, "IFD0 count 0");
        storeU16(bytes, 8u, 1001u, false);
        const DcpParseResult over = parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(over, DcpParseStatus::InvalidIfd, "IFD0 count 1001");
        CHECK(over.error.find("1000") != std::string::npos);
        storeU16(bytes, 8u, 0xFFFFu, false);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidIfd, "IFD0 count 65535");
    }

    {
        // Directory bounds: the 4-byte next-IFD pointer is part of IFD0.
        const std::size_t entry_count = minimal_le.tags().size();
        const std::size_t directory_end = 8u + 2u + entry_count * 12u + 4u;
        CHECK(directory_end < valid_le.size());
        std::vector<std::uint8_t> bytes = valid_le;
        bytes.resize(directory_end - 1u);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidIfd,
                      "IFD0 directory missing last next-IFD byte");
        bytes = valid_le;
        bytes.resize(directory_end);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::TagValueOutOfBounds,
                      "complete directory but missing value payload");
        bytes = valid_le;
        bytes.resize(valid_le.size() - 1u);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::TagValueOutOfBounds,
                      "ColorMatrix1 payload truncated by one byte");
    }

    // 1000 entries are accepted; 1001 are rejected by the explicit limit.
    {
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
        for (int i = 0; i < 999; ++i) {
            builder.addTag(makeUnknownCustom(
                65000u, 0xFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu));
        }
        CHECK(builder.tags().size() == 1000u);
        const std::vector<std::uint8_t> bytes = builder.build();
        checkOk(parseDcpMetadata(bytes.data(), bytes.size()),
                "1000 IFD0 entries accepted");
        builder.addTag(makeUnknownCustom(65000u, 0xFFFFu, 0xFFFFFFFFu,
                                         0xFFFFFFFFu));
        const std::vector<std::uint8_t> too_many = builder.build();
        const DcpParseResult result =
            parseDcpMetadata(too_many.data(), too_many.size());
        checkRejected(result, DcpParseStatus::InvalidIfd,
                      "1001 IFD0 entries rejected");
        CHECK(result.error.find("1000") != std::string::npos);
    }
}

void testMinimalProfiles()
{
    using namespace captraw::dcp;
    for (int endian = 0; endian < 2; ++endian) {
        const bool big_endian = endian != 0;
        const std::string suffix = big_endian ? " (big-endian)" : " (little-endian)";
        DcpBuilder builder = buildMinimal(big_endian);
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result = parseDcpMetadata(bytes.data(), bytes.size());
        checkOk(result, "minimal ColorMatrix1-only DCP" + suffix);
        if (!result.ok()) {
            continue;
        }
        const DcpMetadata& meta = result.metadata;
        const DcpMatrix3 expected = expectedMatrix(colorMatrix1Spec());
        CHECK(meta.color_matrix_1 == expected);
        CHECK(meta.color_matrix_1(0, 0) == 1.0);
        CHECK(meta.color_matrix_1(0, 1) == -0.5);
        CHECK(meta.color_matrix_1(1, 0) == 0.3);
        CHECK(meta.color_matrix_1(2, 2) == 0.01);

        CHECK(!meta.unique_camera_model.has_value());
        CHECK(!meta.profile_name.has_value());
        CHECK(!meta.profile_copyright.has_value());
        CHECK(!meta.embed_policy.has_value());
        CHECK(!meta.calibration_illuminant_1.has_value());
        CHECK(!meta.calibration_illuminant_2.has_value());
        CHECK(!meta.color_matrix_2.has_value());
        CHECK(!meta.forward_matrix_1.has_value());
        CHECK(!meta.forward_matrix_2.has_value());
        CHECK(!meta.hue_sat_map.has_value());
        CHECK(!meta.look_table.has_value());
        CHECK(!meta.tone_curve.has_value());
        CHECK(!meta.baseline_exposure_offset.has_value());
        CHECK(meta.temperature_1 == 0.0);
        CHECK(meta.temperature_2 == 0.0);
        CHECK(!meta.will_interpolate);

        CHECK(loadU16(bytes, 0u, big_endian) ==
              (big_endian ? 0x4D4Du : 0x4949u));
    }
}

void testFullProfiles()
{
    using namespace captraw::dcp;
    const std::vector<Rational> cm1 = colorMatrix1Spec();
    const std::vector<Rational> cm2 = colorMatrix2Spec();
    const std::vector<Rational> fm1 = forwardMatrix1Spec();
    const std::vector<Rational> fm2 = forwardMatrix2Spec();
    const std::vector<HsbModify> hs1_expected = makeHsbExpected(12u, 0.5f);
    const std::vector<HsbModify> hs2_expected = makeHsbExpected(12u, 1.5f);
    const std::vector<HsbModify> look_expected = makeHsbExpected(8u, 0.25f);

    DcpToneCurve expected_curve;
    expected_curve.is_identity = false;
    expected_curve.points = {
        DcpCurvePoint{0.0, 0.0},
        DcpCurvePoint{0.25, 0.125},
        DcpCurvePoint{0.5, 0.5},
        DcpCurvePoint{1.0, 1.0},
    };

    for (int endian = 0; endian < 2; ++endian) {
        const bool big_endian = endian != 0;
        const std::string suffix = big_endian ? " (big-endian)" : " (little-endian)";
        const DcpBuilder builder = buildFull(big_endian);
        const std::vector<std::uint8_t> bytes = builder.build();
        for (std::uint16_t tag : kAllKnownTags) {
            CHECK(findTagIndex(builder, tag) != builder.tags().size());
        }

        // Explicitly inspect inline and offset encodings in the fixture.
        const std::size_t illum_index =
            findTagIndex(builder, kTagCalibrationIlluminant1);
        const std::size_t illum_entry = entryOffset(illum_index);
        CHECK(loadU16(bytes, illum_entry + 8u, big_endian) == 21u);
        const std::size_t policy_index =
            findTagIndex(builder, kTagProfileEmbedPolicy);
        const std::size_t policy_entry = entryOffset(policy_index);
        CHECK(loadU32(bytes, policy_entry + 8u, big_endian) == 3u);
        const std::size_t matrix_index =
            findTagIndex(builder, kTagColorMatrix1);
        const std::size_t matrix_entry = entryOffset(matrix_index);
        const std::uint32_t matrix_offset =
            loadU32(bytes, matrix_entry + 8u, big_endian);
        const std::size_t directory_end =
            8u + 2u + builder.tags().size() * 12u + 4u;
        CHECK(matrix_offset >= directory_end);
        CHECK(static_cast<std::size_t>(matrix_offset) + 72u <= bytes.size());

        const DcpParseResult result = parseDcpMetadata(bytes.data(), bytes.size());
        checkOk(result, "full synthetic DCP" + suffix);
        if (!result.ok()) {
            continue;
        }
        const DcpMetadata& meta = result.metadata;
        CHECK(meta.unique_camera_model.has_value() &&
              *meta.unique_camera_model == "CaptRAW Test Camera");
        CHECK(meta.profile_name.has_value() &&
              *meta.profile_name == "CaptRAW Full Profile");
        CHECK(meta.profile_copyright.has_value() &&
              *meta.profile_copyright ==
                  "Copyright (c) CaptRAW Test Authors");
        CHECK(meta.embed_policy.has_value() &&
              *meta.embed_policy == DcpEmbedPolicy::NoRestrictions);
        CHECK(meta.calibration_illuminant_1.has_value() &&
              *meta.calibration_illuminant_1 == 21u);
        CHECK(meta.calibration_illuminant_2.has_value() &&
              *meta.calibration_illuminant_2 == 17u);
        CHECK(meta.temperature_1 == 6500.0);
        CHECK(meta.temperature_2 == 2850.0);
        CHECK(meta.color_matrix_1 == expectedMatrix(cm1));
        CHECK(meta.color_matrix_2.has_value() &&
              *meta.color_matrix_2 == expectedMatrix(cm2));
        CHECK(meta.forward_matrix_1.has_value() &&
              *meta.forward_matrix_1 == expectedMatrix(fm1));
        CHECK(meta.forward_matrix_2.has_value() &&
              *meta.forward_matrix_2 == expectedMatrix(fm2));

        CHECK(meta.hue_sat_map.has_value());
        if (meta.hue_sat_map.has_value()) {
            const DcpHueSatMap& map = *meta.hue_sat_map;
            CHECK(map.dims.hue_divisions == 3u &&
                  map.dims.sat_divisions == 2u &&
                  map.dims.val_divisions == 2u);
            CHECK(map.data1 == hs1_expected);
            CHECK(map.data2.has_value() && *map.data2 == hs2_expected);
            CHECK(map.encoding.has_value() && *map.encoding == 1u);
            CHECK(map.srgb_gamma);
            CHECK(map.data1.size() == 12u);
            CHECK(map.data1[0].hue_shift == 0.5f);
            CHECK(map.data1[0].sat_scale == 1.0f);
            CHECK(map.data1[0].val_scale == 2.0f);
            CHECK(map.data1[11].hue_shift == 6.0f);
        }

        CHECK(meta.look_table.has_value());
        if (meta.look_table.has_value()) {
            const DcpLookTable& table = *meta.look_table;
            CHECK(table.dims.hue_divisions == 2u &&
                  table.dims.sat_divisions == 2u &&
                  table.dims.val_divisions == 2u);
            CHECK(table.data == look_expected);
            CHECK(table.encoding.has_value() && *table.encoding == 0u);
            CHECK(!table.srgb_gamma);
            CHECK(table.data.size() == 8u);
        }

        CHECK(meta.tone_curve.has_value() &&
              *meta.tone_curve == expected_curve);
        CHECK(meta.baseline_exposure_offset.has_value() &&
              *meta.baseline_exposure_offset == -0.5);
        CHECK(meta.will_interpolate);
    }

    // Encodings are optional; absence preserves nullopt and srgb_gamma=false.
    {
        const DcpBuilder builder = buildFull(false, false);
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result = parseDcpMetadata(bytes.data(), bytes.size());
        checkOk(result, "full DCP without encoding tags");
        if (result.ok()) {
            const DcpMetadata& meta = result.metadata;
            CHECK(meta.hue_sat_map.has_value());
            CHECK(meta.hue_sat_map.has_value() &&
                  !meta.hue_sat_map->encoding.has_value());
            CHECK(meta.hue_sat_map.has_value() &&
                  !meta.hue_sat_map->srgb_gamma);
            CHECK(meta.look_table.has_value());
            CHECK(meta.look_table.has_value() &&
                  !meta.look_table->encoding.has_value());
            CHECK(meta.look_table.has_value() &&
                  !meta.look_table->srgb_gamma);
        }
    }
}

void testIlluminantTemperature()
{
    using captraw::dcp::illuminantTemperature;
    struct Case {
        std::uint16_t source;
        double kelvin;
    };
    const Case cases[] = {
        {3u, 2850.0},   {17u, 2850.0}, {24u, 3200.0}, {23u, 5000.0},
        {20u, 5500.0},  {1u, 5500.0},  {9u, 5500.0},  {4u, 5500.0},
        {18u, 5500.0},  {21u, 6500.0}, {19u, 6500.0}, {10u, 6500.0},
        {22u, 7500.0},  {11u, 7500.0}, {12u, 6400.0}, {13u, 5050.0},
        {14u, 4150.0},  {2u, 4150.0},  {15u, 3525.0}, {16u, 2925.0},
        {0u, 0.0},      {255u, 0.0},   {8u, 0.0},     {99u, 0.0},
        {65535u, 0.0},
    };
    for (const Case& item : cases) {
        ++g_checks;
        if (illuminantTemperature(item.source) != item.kelvin) {
            ++g_failures;
            std::fprintf(stderr,
                         "FAIL illuminantTemperature(%u) = %.17g expected %.17g\n",
                         static_cast<unsigned>(item.source),
                         illuminantTemperature(item.source), item.kelvin);
        }
    }
}

void testOptionalCombinationsAndInterpolation()
{
    using namespace captraw::dcp;
    auto parseBuilder = [](const DcpBuilder& builder) {
        const std::vector<std::uint8_t> bytes = builder.build();
        return parseDcpMetadata(bytes.data(), bytes.size());
    };

    // Only illuminant 1, plus name/model fields.
    {
        DcpBuilder builder = buildMinimal(false);
        addShort(builder, kTagCalibrationIlluminant1, 23u);
        addAscii(builder, kTagProfileName, "Only Name");
        addAscii(builder, kTagUniqueCameraModel, "Only Model");
        addAscii(builder, kTagProfileCopyright, "Only Copyright");
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "minimal with illuminant 1");
        if (result.ok()) {
            CHECK(result.metadata.temperature_1 == 5000.0);
            CHECK(result.metadata.temperature_2 == 0.0);
            CHECK(!result.metadata.will_interpolate);
            CHECK(result.metadata.profile_name.has_value() &&
                  *result.metadata.profile_name == "Only Name");
            CHECK(result.metadata.unique_camera_model.has_value() &&
                  *result.metadata.unique_camera_model == "Only Model");
            CHECK(result.metadata.profile_copyright.has_value() &&
                  *result.metadata.profile_copyright == "Only Copyright");
        }
    }

    // Illuminant 2 without ColorMatrix2: parsed raw matrix2 is absent; ART
    // would fall back to matrix1, so will_interpolate stays false.
    {
        DcpBuilder builder = buildMinimal(false);
        addShort(builder, kTagCalibrationIlluminant2, 21u);
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "illuminant2 without ColorMatrix2");
        if (result.ok()) {
            CHECK(result.metadata.calibration_illuminant_2.has_value() &&
                  *result.metadata.calibration_illuminant_2 == 21u);
            CHECK(result.metadata.temperature_2 == 6500.0);
            CHECK(!result.metadata.color_matrix_2.has_value());
            CHECK(!result.metadata.will_interpolate);
        }
    }

    // ColorMatrix2 without CalibrationIlluminant2 is stored but does not make
    // will_interpolate true, matching ART's constructor.
    {
        DcpBuilder builder = buildMinimal(false);
        addRationals(builder, kTagColorMatrix2, colorMatrix2Spec());
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "ColorMatrix2 without illuminant2");
        if (result.ok()) {
            CHECK(result.metadata.color_matrix_2.has_value() &&
                  *result.metadata.color_matrix_2 ==
                      expectedMatrix(colorMatrix2Spec()));
            CHECK(!result.metadata.will_interpolate);
        }
    }

    // Illuminant 2 and a different ColorMatrix2 enable interpolation.
    {
        DcpBuilder builder = buildMinimal(false);
        addShort(builder, kTagCalibrationIlluminant2, 21u);
        addRationals(builder, kTagColorMatrix2, colorMatrix2Spec());
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "illuminant2 with different ColorMatrix2");
        if (result.ok()) {
            CHECK(result.metadata.will_interpolate);
        }
    }

    // Forward matrices: only differing pair triggers interpolation.
    {
        DcpBuilder builder = buildMinimal(false);
        addRationals(builder, kTagForwardMatrix1, forwardMatrix1Spec());
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "ForwardMatrix1 only");
        if (result.ok()) {
            CHECK(result.metadata.forward_matrix_1.has_value());
            CHECK(!result.metadata.forward_matrix_2.has_value());
            CHECK(!result.metadata.will_interpolate);
        }
    }
    {
        DcpBuilder builder = buildMinimal(false);
        addRationals(builder, kTagForwardMatrix1, forwardMatrix1Spec());
        addRationals(builder, kTagForwardMatrix2, forwardMatrix1Spec());
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "equal ForwardMatrix1/2");
        if (result.ok()) {
            CHECK(!result.metadata.will_interpolate);
        }
    }
    {
        DcpBuilder builder = buildMinimal(false);
        addRationals(builder, kTagForwardMatrix1, forwardMatrix1Spec());
        addRationals(builder, kTagForwardMatrix2, forwardMatrix2Spec());
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "different ForwardMatrix1/2");
        if (result.ok()) {
            CHECK(result.metadata.will_interpolate);
        }
    }

    // HueSat tables: data2 only counts when illuminant2 exists.
    {
        DcpBuilder builder = buildMinimal(false);
        addLongs(builder, kTagHueSatMapDims, {1u, 2u, 1u});
        addFloats(builder, kTagHueSatMapData1,
                  flattenHsb(makeHsbExpected(2u, 0.5f)));
        addFloats(builder, kTagHueSatMapData2,
                  flattenHsb(makeHsbExpected(2u, 1.5f)));
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "two HueSat tables without illuminant2");
        if (result.ok()) {
            CHECK(result.metadata.hue_sat_map.has_value() &&
                  result.metadata.hue_sat_map->data2.has_value());
            CHECK(!result.metadata.will_interpolate);
        }
    }
    {
        DcpBuilder builder = buildMinimal(false);
        addShort(builder, kTagCalibrationIlluminant2, 21u);
        addLongs(builder, kTagHueSatMapDims, {1u, 2u, 1u});
        addFloats(builder, kTagHueSatMapData1,
                  flattenHsb(makeHsbExpected(2u, 0.5f)));
        addFloats(builder, kTagHueSatMapData2,
                  flattenHsb(makeHsbExpected(2u, 1.5f)));
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "two HueSat tables with illuminant2");
        if (result.ok()) {
            CHECK(result.metadata.will_interpolate);
        }
    }
    {
        DcpBuilder builder = buildMinimal(false);
        addShort(builder, kTagCalibrationIlluminant2, 21u);
        addLongs(builder, kTagHueSatMapDims, {1u, 2u, 1u});
        addFloats(builder, kTagHueSatMapData1,
                  flattenHsb(makeHsbExpected(2u, 0.5f)));
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "single HueSat table with illuminant2");
        if (result.ok()) {
            CHECK(result.metadata.hue_sat_map.has_value() &&
                  !result.metadata.hue_sat_map->data2.has_value());
            CHECK(!result.metadata.will_interpolate);
        }
    }

    // ProfileEmbedPolicy accepts 0..3 and stores the raw enum value.
    for (std::uint32_t policy = 0u; policy <= 3u; ++policy) {
        DcpBuilder builder = buildMinimal(false);
        addLong(builder, kTagProfileEmbedPolicy, policy);
        const DcpParseResult result = parseBuilder(builder);
        checkOk(result, "embed policy " + std::to_string(policy));
        if (result.ok()) {
            CHECK(result.metadata.embed_policy.has_value());
            CHECK(result.metadata.embed_policy.has_value() &&
                  static_cast<std::uint32_t>(*result.metadata.embed_policy) ==
                      policy);
        }
    }
}

void testSecondIlluminantSentinel()
{
    using namespace captraw::dcp;
    auto parseBuilder = [](const DcpBuilder& builder) {
        const std::vector<std::uint8_t> bytes = builder.build();
        return parseDcpMetadata(bytes.data(), bytes.size());
    };
    auto addDualHueSat = [](DcpBuilder& builder) {
        addLongs(builder, kTagHueSatMapDims, {1u, 2u, 1u});
        addFloats(builder, kTagHueSatMapData1,
                  flattenHsb(makeHsbExpected(2u, 0.5f)));
        addFloats(builder, kTagHueSatMapData2,
                  flattenHsb(makeHsbExpected(2u, 1.5f)));
    };

    // ART stores CalibrationIlluminant2 in a signed short, so 0xFFFF becomes
    // short(-1), the same sentinel as a missing tag. Every other value,
    // including 0, 32768 and 65534, is active for ART's constructor checks.
    const std::uint16_t values[] = {65535u, 65534u, 32768u, 0u};
    for (std::uint16_t value : values) {
        const bool active = value != 0xFFFFu;
        const std::string label =
            "CalibrationIlluminant2=" + std::to_string(value);

        // Only the second illuminant tag: no matrix2/forward/hue tables.
        {
            DcpBuilder builder = buildMinimal(false);
            addShort(builder, kTagCalibrationIlluminant2, value);
            const DcpParseResult result = parseBuilder(builder);
            checkOk(result, label + " only");
            if (result.ok()) {
                CHECK(result.metadata.calibration_illuminant_2.has_value() &&
                      *result.metadata.calibration_illuminant_2 == value);
                CHECK(result.metadata.temperature_2 == 0.0);
                CHECK(!result.metadata.color_matrix_2.has_value());
                CHECK(!result.metadata.will_interpolate);
            }
        }

        // Different ColorMatrix2: effective only for a non-sentinel value.
        {
            DcpBuilder builder = buildMinimal(false);
            addShort(builder, kTagCalibrationIlluminant2, value);
            addRationals(builder, kTagColorMatrix2, colorMatrix2Spec());
            const DcpParseResult result = parseBuilder(builder);
            checkOk(result, label + " with different ColorMatrix2");
            if (result.ok()) {
                CHECK(result.metadata.calibration_illuminant_2.has_value() &&
                      *result.metadata.calibration_illuminant_2 == value);
                CHECK(result.metadata.color_matrix_2.has_value() &&
                      *result.metadata.color_matrix_2 ==
                          expectedMatrix(colorMatrix2Spec()));
                CHECK(result.metadata.will_interpolate == active);
            }
        }

        // ColorMatrix2 equal to ColorMatrix1 (including ART's fallback when
        // 50722 is absent) never changes will_interpolate by itself.
        {
            DcpBuilder builder = buildMinimal(false);
            addShort(builder, kTagCalibrationIlluminant2, value);
            addRationals(builder, kTagColorMatrix2, colorMatrix1Spec());
            const DcpParseResult result = parseBuilder(builder);
            checkOk(result, label + " with equal ColorMatrix2");
            if (result.ok()) {
                CHECK(result.metadata.color_matrix_2.has_value() &&
                      *result.metadata.color_matrix_2 ==
                          expectedMatrix(colorMatrix1Spec()));
                CHECK(!result.metadata.will_interpolate);
            }
        }

        // Both HueSat tables: Data2 stays parsed/retained, but ART's color
        // branch only runs for an active second illuminant.
        {
            DcpBuilder builder = buildMinimal(false);
            addShort(builder, kTagCalibrationIlluminant2, value);
            addDualHueSat(builder);
            const DcpParseResult result = parseBuilder(builder);
            checkOk(result, label + " with dual HueSat tables");
            if (result.ok()) {
                CHECK(result.metadata.hue_sat_map.has_value());
                CHECK(result.metadata.hue_sat_map.has_value() &&
                      result.metadata.hue_sat_map->data2.has_value());
                CHECK(result.metadata.hue_sat_map.has_value() &&
                      result.metadata.hue_sat_map->data2.has_value() &&
                      result.metadata.hue_sat_map->data2->size() == 2u);
                CHECK(result.metadata.will_interpolate == active);
            }
        }

        // ForwardMatrix1 + ForwardMatrix2 differ: ART's forward-matrix branch
        // does not depend on the illuminant2 sentinel.
        {
            DcpBuilder builder = buildMinimal(false);
            addShort(builder, kTagCalibrationIlluminant2, value);
            addRationals(builder, kTagForwardMatrix1, forwardMatrix1Spec());
            addRationals(builder, kTagForwardMatrix2, forwardMatrix2Spec());
            const DcpParseResult result = parseBuilder(builder);
            checkOk(result, label + " with different ForwardMatrix1/2");
            if (result.ok()) {
                CHECK(result.metadata.forward_matrix_2.has_value());
                CHECK(result.metadata.will_interpolate);
            }
        }

        // Equal forward matrices add nothing by themselves.
        {
            DcpBuilder builder = buildMinimal(false);
            addShort(builder, kTagCalibrationIlluminant2, value);
            addRationals(builder, kTagForwardMatrix1, forwardMatrix1Spec());
            addRationals(builder, kTagForwardMatrix2, forwardMatrix1Spec());
            const DcpParseResult result = parseBuilder(builder);
            checkOk(result, label + " with equal ForwardMatrix1/2");
            if (result.ok()) {
                CHECK(!result.metadata.will_interpolate);
            }
        }

        // Equal forward matrices plus both HueSat tables: the forward branch's
        // hue-table condition uses deltas_2, which ART fills only for an
        // active second illuminant.
        {
            DcpBuilder builder = buildMinimal(false);
            addShort(builder, kTagCalibrationIlluminant2, value);
            addRationals(builder, kTagForwardMatrix1, forwardMatrix1Spec());
            addRationals(builder, kTagForwardMatrix2, forwardMatrix1Spec());
            addDualHueSat(builder);
            const DcpParseResult result = parseBuilder(builder);
            checkOk(result, label + " with equal ForwardMatrix1/2 and dual HueSat tables");
            if (result.ok()) {
                CHECK(result.metadata.hue_sat_map.has_value() &&
                      result.metadata.hue_sat_map->data2.has_value());
                CHECK(result.metadata.will_interpolate == active);
            }
        }

        // Different ColorMatrix2 plus dual HueSat tables: both color branches
        // are gated by the same effective-second-illuminant test.
        {
            DcpBuilder builder = buildMinimal(false);
            addShort(builder, kTagCalibrationIlluminant2, value);
            addRationals(builder, kTagColorMatrix2, colorMatrix2Spec());
            addDualHueSat(builder);
            const DcpParseResult result = parseBuilder(builder);
            checkOk(result, label + " with ColorMatrix2 and dual HueSat tables");
            if (result.ok()) {
                CHECK(result.metadata.color_matrix_2.has_value() &&
                      *result.metadata.color_matrix_2 ==
                          expectedMatrix(colorMatrix2Spec()));
                CHECK(result.metadata.hue_sat_map.has_value() &&
                      result.metadata.hue_sat_map->data2.has_value());
                CHECK(result.metadata.will_interpolate == active);
            }
        }
    }
}

void testStructureRejections()
{
    using namespace captraw::dcp;
    const DcpBuilder full = buildFull(false);
    const std::vector<std::uint8_t> full_bytes = full.build();

    // Duplicate known tags.
    {
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
        addRationals(builder, kTagColorMatrix1, colorMatrix2Spec());
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result = parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::DuplicateTag,
                      "duplicate ColorMatrix1");
        CHECK(result.error.find("50721") != std::string::npos);
    }
    {
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
        addAscii(builder, kTagProfileName, "First");
        addAscii(builder, kTagProfileName, "Second");
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result = parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::DuplicateTag,
                      "duplicate ProfileName");
        CHECK(result.error.find("50936") != std::string::npos);
    }

    // Every parsed DCP tag rejects a wrong TIFF type, even when only its type
    // field is changed to another type of the same byte size.
    for (std::uint16_t tag : kAllKnownTags) {
        const std::size_t index = findTagIndex(full, tag);
        CHECK(index < full.tags().size());
        std::vector<std::uint8_t> bytes = full_bytes;
        const std::uint16_t original_type = full.tags()[index].type;
        const std::uint16_t wrong_type =
            original_type == kTypeShort ? kTypeLong : kTypeShort;
        storeU16(bytes, entryOffset(index) + 2u, wrong_type, false);
        const DcpParseResult result = parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::InvalidTagType,
                      "bad type for tag " + std::to_string(tag));
    }

    // Zero count is rejected for every parsed DCP tag.
    for (std::uint16_t tag : kAllKnownTags) {
        const std::size_t index = findTagIndex(full, tag);
        std::vector<std::uint8_t> bytes = full_bytes;
        storeU32(bytes, entryOffset(index) + 4u, 0u, false);
        const DcpParseResult result = parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::InvalidTagCount,
                      "zero count for tag " + std::to_string(tag));
    }

    // Wrong fixed counts and table data counts.
    struct CountCase {
        std::uint16_t tag;
        std::uint32_t count;
    };
    const CountCase count_cases[] = {
        {kTagColorMatrix1, 8u},
        {kTagColorMatrix1, 10u},
        {kTagColorMatrix1, 0xFFFFFFFFu},
        {kTagColorMatrix2, 10u},
        {kTagForwardMatrix1, 8u},
        {kTagForwardMatrix2, 10u},
        {kTagCalibrationIlluminant1, 2u},
        {kTagCalibrationIlluminant2, 2u},
        {kTagProfileEmbedPolicy, 2u},
        {kTagHueSatMapDims, 2u},
        {kTagHueSatMapDims, 4u},
        {kTagHueSatMapData1, 35u},
        {kTagHueSatMapData1, 39u},
        {kTagHueSatMapData2, 33u},
        {kTagHueSatMapEncoding, 2u},
        {kTagLookTableDims, 2u},
        {kTagLookTableData, 23u},
        {kTagLookTableEncoding, 2u},
        {kTagProfileToneCurve, 2u},
        {kTagProfileToneCurve, 7u},
        {kTagBaselineExposureOffset, 2u},
    };
    for (const CountCase& item : count_cases) {
        const std::size_t index = findTagIndex(full, item.tag);
        CHECK(index < full.tags().size());
        std::vector<std::uint8_t> bytes = full_bytes;
        storeU32(bytes, entryOffset(index) + 4u, item.count, false);
        const DcpParseResult result = parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::InvalidTagCount,
                      "bad count " + std::to_string(item.count) + " for tag " +
                          std::to_string(item.tag));
    }

    // Out-of-bounds value offsets and truncated payloads.
    {
        const std::size_t index = findTagIndex(full, kTagColorMatrix1);
        const std::size_t entry = entryOffset(index);
        const std::vector<std::uint32_t> bad_offsets = {
            static_cast<std::uint32_t>(full_bytes.size()),
            static_cast<std::uint32_t>(full_bytes.size() - 8u),
            0xFFFFFFFFu,
        };
        for (std::uint32_t offset : bad_offsets) {
            std::vector<std::uint8_t> bytes = full_bytes;
            storeU32(bytes, entry + 8u, offset, false);
            const DcpParseResult result =
                parseDcpMetadata(bytes.data(), bytes.size());
            checkRejected(result, DcpParseStatus::TagValueOutOfBounds,
                          "ColorMatrix1 value offset " +
                              std::to_string(offset));
        }
        // Original boundary offset near the end of the buffer is accepted.
        const std::uint32_t original_offset = loadU32(full_bytes, entry + 8u, false);
        std::vector<std::uint8_t> bytes = full_bytes;
        storeU32(bytes, entry + 8u,
                 static_cast<std::uint32_t>(full_bytes.size() - 72u), false);
        // This overlaps the final BaselineExposureOffset bytes but stays within
        // the buffer and still parses as a matrix (content is arbitrary but
        // rational denominators happen to be readable bytes); just ensure no
        // out-of-bounds crash. Restore the original offset for the full check.
        (void)parseDcpMetadata(bytes.data(), bytes.size());
        storeU32(bytes, entry + 8u, original_offset, false);
        checkOk(parseDcpMetadata(bytes.data(), bytes.size()),
                "restored ColorMatrix1 offset");
    }

    // Every prefix truncation of the full DCP must be rejected safely.
    for (std::size_t length = 0; length < full_bytes.size(); ++length) {
        const DcpParseResult result =
            parseDcpMetadata(full_bytes.data(), length);
        ++g_checks;
        if (result.ok() || result.error.empty()) {
            ++g_failures;
            std::fprintf(stderr,
                         "FAIL full DCP prefix truncated to %zu bytes was "
                         "accepted\n",
                         length);
        }
    }

    // Missing required tag.
    {
        DcpBuilder builder(false);
        addAscii(builder, kTagProfileName, "No Matrix");
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result = parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::MissingRequiredTag,
                      "missing ColorMatrix1");
        CHECK(result.error.find("50721") != std::string::npos);
    }
}

void testValueRejections()
{
    using namespace captraw::dcp;

    // Embed policy outside 0..3.
    for (std::uint32_t policy : {4u, 0xFFFFFFFFu}) {
        DcpBuilder builder = buildMinimal(false);
        addLong(builder, kTagProfileEmbedPolicy, policy);
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result =
            parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::InvalidTagValue,
                      "embed policy out of range " + std::to_string(policy));
    }

    // ASCII must end with NUL; text stops at the first NUL like ART.
    {
        RawTag no_nul_tag;
        no_nul_tag.tag = kTagProfileName;
        no_nul_tag.type = kTypeAscii;
        no_nul_tag.count = 6u;
        no_nul_tag.value.assign({'N', 'o', 'N', 'U', 'L', '!'});
        const DcpParseResult no_nul = parseWithExtra(no_nul_tag);
        checkRejected(no_nul, DcpParseStatus::InvalidTagValue,
                      "ASCII without trailing NUL");
        CHECK(no_nul.error.find("NUL") != std::string::npos);

        RawTag embedded;
        embedded.tag = kTagProfileName;
        embedded.type = kTypeAscii;
        embedded.count = 6u;
        embedded.value = {'A', 'B', 0u, 'C', 'D', 0u};
        const DcpParseResult embedded_result = parseWithExtra(embedded);
        checkOk(embedded_result, "ASCII with embedded NUL");
        CHECK(embedded_result.metadata.profile_name.has_value() &&
              *embedded_result.metadata.profile_name == "AB");

        RawTag empty;
        empty.tag = kTagProfileName;
        empty.type = kTypeAscii;
        empty.count = 1u;
        empty.value = {0u};
        const DcpParseResult empty_result = parseWithExtra(empty);
        checkOk(empty_result, "empty ASCII string");
        CHECK(empty_result.metadata.profile_name.has_value() &&
              empty_result.metadata.profile_name->empty());
    }

    // Zero rational denominators in matrix and baseline offset.
    {
        std::vector<Rational> zero_denominator = colorMatrix1Spec();
        zero_denominator[4] = {1, 0};
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, zero_denominator);
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result =
            parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::InvalidTagValue,
                      "ColorMatrix1 zero denominator");
        CHECK(result.error.find("denominator") != std::string::npos);
    }
    {
        RawTag baseline;
        baseline.tag = kTagBaselineExposureOffset;
        baseline.type = kTypeSrational;
        baseline.count = 1u;
        appendI32(baseline.value, 1, false);
        appendI32(baseline.value, 0, false);
        const DcpParseResult result = parseWithExtra(baseline);
        checkRejected(result, DcpParseStatus::InvalidTagValue,
                      "BaselineExposureOffset zero denominator");
        CHECK(result.error.find("denominator") != std::string::npos);
    }

    // Tone curve validation.
    {
        auto curveResult = [](const std::vector<float>& values) {
            return parseWithExtra(makeFloatsTag(kTagProfileToneCurve, values));
        };
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();

        const DcpParseResult nan_result =
            curveResult({0.0f, 0.0f, nan, 0.5f, 0.5f, 0.5f, 1.0f, 1.0f});
        checkRejected(nan_result, DcpParseStatus::InvalidTagValue,
                      "tone curve NaN");
        CHECK(nan_result.error.find("finite") != std::string::npos);

        checkRejected(curveResult({0.0f, 0.0f, 0.5f, inf, 0.75f, 0.5f, 1.0f,
                                   1.0f}),
                      DcpParseStatus::InvalidTagValue, "tone curve Inf y");
        checkRejected(curveResult({0.0f, 0.0f, 0.5f, 0.25f, 0.4f, 0.5f, 1.0f,
                                   1.0f}),
                      DcpParseStatus::InvalidTagValue,
                      "tone curve decreasing x");
        checkRejected(curveResult({0.0f, 0.0f, 0.5f, 0.25f, 0.5f, 0.5f, 1.0f,
                                   1.0f}),
                      DcpParseStatus::InvalidTagValue,
                      "tone curve equal x");
        checkRejected(curveResult({0.0f, 0.0f, 0.5f, 0.5f, 1.25f, 0.5f, 1.0f,
                                   1.0f}),
                      DcpParseStatus::InvalidTagValue, "tone curve x > 1");
        checkRejected(curveResult({0.0f, 0.0f, -0.25f, 0.5f, 0.5f, 0.5f, 1.0f,
                                   1.0f}),
                      DcpParseStatus::InvalidTagValue, "tone curve x < 0");
        checkRejected(curveResult({0.0f, 0.0f, 0.5f, 0.5f, 0.75f, 1.5f, 1.0f,
                                   1.0f}),
                      DcpParseStatus::InvalidTagValue, "tone curve y > 1");
        checkRejected(curveResult({0.0f, 0.0f, 0.5f, -0.25f, 0.75f, 0.5f, 1.0f,
                                   1.0f}),
                      DcpParseStatus::InvalidTagValue, "tone curve y < 0");

        // Odd count and count below two points.
        const DcpParseResult odd_result = parseWithExtra(
            makeFloatsTag(kTagProfileToneCurve,
                          {0.0f, 0.0f, 0.5f, 0.5f, 1.0f}));
        checkRejected(odd_result, DcpParseStatus::InvalidTagCount,
                      "tone curve odd count");
        const DcpParseResult short_result = parseWithExtra(
            makeFloatsTag(kTagProfileToneCurve, {0.0f, 0.0f}));
        checkRejected(short_result, DcpParseStatus::InvalidTagCount,
                      "tone curve count 2");

        // Valid identity curve: data preserved, is_identity=true.
        const DcpParseResult identity_result = curveResult(
            {0.0f, 0.0f, 0.25f, 0.25f, 0.5f, 0.5f, 1.0f, 1.0f});
        checkOk(identity_result, "identity tone curve");
        CHECK(identity_result.metadata.tone_curve.has_value());
        if (identity_result.metadata.tone_curve.has_value()) {
            const DcpToneCurve& curve = *identity_result.metadata.tone_curve;
            CHECK(curve.is_identity);
            CHECK(curve.points.size() == 4u);
            CHECK(curve.points[0].x == 0.0 && curve.points[0].y == 0.0);
            CHECK(curve.points[3].x == 1.0 && curve.points[3].y == 1.0);
        }

        // Minimal valid two-point, non-identity curve (count == 4).
        const DcpParseResult two_point_result =
            curveResult({0.0f, 0.0f, 1.0f, 0.5f});
        checkOk(two_point_result, "two-point tone curve");
        CHECK(two_point_result.metadata.tone_curve.has_value());
        if (two_point_result.metadata.tone_curve.has_value()) {
            const DcpToneCurve& curve = *two_point_result.metadata.tone_curve;
            CHECK(!curve.is_identity);
            CHECK(curve.points.size() == 2u);
            CHECK(curve.points[1].x == 1.0 && curve.points[1].y == 0.5);
        }
    }

    // Non-finite HueSatMap and LookTable entries.
    {
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
        addLongs(builder, kTagHueSatMapDims, {1u, 2u, 1u});
        addFloats(builder, kTagHueSatMapData1,
                  {0.0f, 0.0f, 1.0f, 0.0f,
                   std::numeric_limits<float>::quiet_NaN(), 1.0f});
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result =
            parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::InvalidTagValue,
                      "HueSatMapData1 NaN");
        CHECK(result.error.find("finite") != std::string::npos);
    }
    {
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
        addLongs(builder, kTagLookTableDims, {1u, 2u, 1u});
        addFloats(builder, kTagLookTableData,
                  {0.0f, 0.0f, 1.0f, 0.0f, 1.0f,
                   std::numeric_limits<float>::infinity()});
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result =
            parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::InvalidTagValue,
                      "LookTableData Inf");
        CHECK(result.error.find("finite") != std::string::npos);
    }

    // Invalid HueSatMap/LookTable dimensions.
    {
        struct DimsCase {
            std::uint32_t h;
            std::uint32_t s;
            std::uint32_t v;
            const char* label;
            bool expect_limit;
        };
        const DimsCase cases[] = {
            {0u, 2u, 1u, "hue 0", false},
            {1u, 1u, 1u, "saturation 1", false},
            {1u, 2u, 0u, "value 0", false},
            {0xFFFFFFFFu, 2u, 1u, "huge hue", true},
            {100001u, 1000u, 1000u, "product over limit", true},
            {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, "all huge", true},
        };
        for (const DimsCase& item : cases) {
            DcpBuilder builder(false);
            addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
            addLongs(builder, kTagHueSatMapDims, {item.h, item.s, item.v});
            addFloats(builder, kTagHueSatMapData1,
                      {0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f});
            const std::vector<std::uint8_t> bytes = builder.build();
            const DcpParseResult result =
                parseDcpMetadata(bytes.data(), bytes.size());
            checkRejected(result, DcpParseStatus::InvalidTagValue,
                          std::string("bad HueSat dims: ") + item.label);
            if (item.expect_limit) {
                CHECK(result.error.find("limit") != std::string::npos);
            }
        }
    }

    // Presence/dependency inconsistencies.
    {
        const RawTag fiveFloats = makeFloatsTag(
            kTagHueSatMapData1, {0.0f, 0.0f, 1.0f, 0.0f, 1.0f});
        checkRejected(parseWithExtra(fiveFloats), DcpParseStatus::InvalidTagValue,
                      "HueSatMapData1 without dims");
        checkRejected(
            parseWithExtra(makeFloatsTag(
                kTagHueSatMapData2, {0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f})),
            DcpParseStatus::InvalidTagValue, "HueSatMapData2 without dims");
        checkRejected(parseWithExtra(fiveFloats), DcpParseStatus::InvalidTagValue,
                      "HueSatMapData1 alone rejected again");
    }
    {
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
        addLongs(builder, kTagHueSatMapDims, {1u, 2u, 1u});
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result =
            parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::InvalidTagValue,
                      "HueSatMapDims without Data1");
        CHECK(result.error.find("Data1") != std::string::npos);
    }
    {
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
        addLong(builder, kTagHueSatMapEncoding, 0u);
        const std::vector<std::uint8_t> bytes = builder.build();
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidTagValue,
                      "HueSatMapEncoding without map");
    }
    {
        checkRejected(
            parseWithExtra(makeFloatsTag(
                kTagLookTableData, {0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f})),
            DcpParseStatus::InvalidTagValue, "LookTableData without dims");
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
        addLong(builder, kTagLookTableEncoding, 0u);
        const std::vector<std::uint8_t> bytes = builder.build();
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidTagValue,
                      "LookTableEncoding without table");
    }
    {
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
        addLongs(builder, kTagLookTableDims, {1u, 2u, 1u});
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result =
            parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::InvalidTagValue,
                      "LookTableDims without Data");
        CHECK(result.error.find("Data") != std::string::npos);
    }

    // Data counts must equal hue*sat*val*3.
    {
        struct DataCase {
            std::uint16_t dims_tag;
            std::uint16_t data_tag;
            std::vector<float> values;
            const char* label;
        };
        const std::vector<float> five = {0.0f, 0.0f, 1.0f, 0.0f, 1.0f};
        const std::vector<float> nine = {0.0f, 0.0f, 1.0f, 0.0f, 1.0f,
                                         0.0f, 1.0f, 0.0f, 1.0f};
        const DataCase cases[] = {
            {kTagHueSatMapDims, kTagHueSatMapData1, five, "HueSatData1 too few"},
            {kTagHueSatMapDims, kTagHueSatMapData1, nine, "HueSatData1 too many"},
            {kTagLookTableDims, kTagLookTableData, five, "LookData too few"},
            {kTagLookTableDims, kTagLookTableData, nine, "LookData too many"},
        };
        for (const DataCase& item : cases) {
            DcpBuilder builder(false);
            addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
            addLongs(builder, item.dims_tag, {1u, 2u, 1u});
            addFloats(builder, item.data_tag, item.values);
            const std::vector<std::uint8_t> bytes = builder.build();
            const DcpParseResult result =
                parseDcpMetadata(bytes.data(), bytes.size());
            checkRejected(result, DcpParseStatus::InvalidTagCount, item.label);
        }
    }
    {
        // HueSatMapData2 present with dims and valid Data1 but wrong count.
        DcpBuilder builder(false);
        addRationals(builder, kTagColorMatrix1, colorMatrix1Spec());
        addLongs(builder, kTagHueSatMapDims, {1u, 2u, 1u});
        addFloats(builder, kTagHueSatMapData1,
                  {0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f});
        addFloats(builder, kTagHueSatMapData2,
                  {0.0f, 0.0f, 1.0f, 0.0f, 1.0f});
        const std::vector<std::uint8_t> bytes = builder.build();
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidTagCount,
                      "HueSatMapData2 wrong count");
    }
}

void testDngEmbeddedIfd0()
{
    using namespace captraw::dcp;
    const DcpMatrix3 expected_matrix = expectedMatrix(colorMatrix1Spec());

    for (int endian = 0; endian < 2; ++endian) {
        const bool big_endian = endian != 0;
        const std::string suffix =
            big_endian ? " (big-endian)" : " (little-endian)";
        const DcpBuilder builder = buildDngIfd0(big_endian);
        std::vector<std::uint8_t> bytes = builder.build();

        // Move the large skipped tag's value offset to exactly buffer EOF:
        // it is out of bounds for 4096 FLOATs and must never be dereferenced.
        const std::size_t large_index = findTagIndex(builder, 65002u);
        CHECK(large_index < builder.tags().size());
        storeU32(bytes, entryOffset(large_index) + 8u,
                 static_cast<std::uint32_t>(bytes.size()), big_endian);
        CHECK(loadU32(bytes, entryOffset(large_index) + 8u, big_endian) ==
              bytes.size());
        CHECK(loadU32(bytes, entryOffset(large_index) + 4u, big_endian) ==
              4096u);
        const std::size_t oob_index = findTagIndex(builder, 50932u);
        CHECK(oob_index < builder.tags().size());
        CHECK(loadU32(bytes, entryOffset(oob_index) + 8u, big_endian) ==
              0xFFFFFFF0u);

        // The DNGVersion/DNGBackwardVersion BYTE[4] values are really present.
        const std::size_t version_index = findTagIndex(builder, kTagDngVersion);
        CHECK(version_index < builder.tags().size());
        CHECK(bytes[entryOffset(version_index) + 8u] == 1u);
        CHECK(bytes[entryOffset(version_index) + 9u] == 4u);
        CHECK(bytes[entryOffset(version_index) + 10u] == 0u);
        CHECK(bytes[entryOffset(version_index) + 11u] == 0u);

        const DcpParseResult result =
            parseDcpMetadata(bytes.data(), bytes.size());
        checkOk(result, "synthetic DNG IFD0 with embedded DCP tags" + suffix);
        if (result.ok()) {
            const DcpMetadata& meta = result.metadata;
            CHECK(meta.unique_camera_model.has_value() &&
                  *meta.unique_camera_model == "CaptRAW DNG Camera");
            CHECK(meta.profile_name.has_value() &&
                  *meta.profile_name == "CaptRAW Embedded DNG Profile");
            CHECK(!meta.profile_copyright.has_value());
            CHECK(!meta.embed_policy.has_value());
            CHECK(meta.color_matrix_1 == expected_matrix);
            CHECK(meta.calibration_illuminant_1.has_value() &&
                  *meta.calibration_illuminant_1 == 21u);
            CHECK(meta.temperature_1 == 6500.0);
            CHECK(!meta.calibration_illuminant_2.has_value());
            CHECK(!meta.color_matrix_2.has_value());
            CHECK(!meta.forward_matrix_1.has_value());
            CHECK(!meta.forward_matrix_2.has_value());
            CHECK(!meta.hue_sat_map.has_value());
            CHECK(!meta.look_table.has_value());
            CHECK(!meta.tone_curve.has_value());
            CHECK(!meta.baseline_exposure_offset.has_value());
            CHECK(!meta.will_interpolate);
        }

        // Skipping unknown tags does not relax IFD0 structure checks.
        const std::size_t directory_end =
            8u + 2u + builder.tags().size() * 12u + 4u;
        const std::size_t profile_index =
            findTagIndex(builder, kTagProfileName);
        CHECK(profile_index < builder.tags().size());
        const std::size_t parsed_end =
            static_cast<std::size_t>(
                loadU32(bytes, entryOffset(profile_index) + 8u, big_endian)) +
            static_cast<std::size_t>(
                loadU32(bytes, entryOffset(profile_index) + 4u, big_endian));
        CHECK(parsed_end > directory_end);
        CHECK(parsed_end < bytes.size());
        {
            std::vector<std::uint8_t> truncated = bytes;
            truncated.resize(directory_end - 1u);
            checkRejected(parseDcpMetadata(truncated.data(), truncated.size()),
                          DcpParseStatus::InvalidIfd,
                          "DNG IFD0 missing last next-IFD byte" + suffix);
            truncated = bytes;
            truncated.resize(directory_end - 4u);
            checkRejected(parseDcpMetadata(truncated.data(), truncated.size()),
                          DcpParseStatus::InvalidIfd,
                          "DNG IFD0 missing entire next-IFD pointer" + suffix);
            truncated = bytes;
            truncated.resize(directory_end);
            checkRejected(parseDcpMetadata(truncated.data(), truncated.size()),
                          DcpParseStatus::TagValueOutOfBounds,
                          "DNG complete IFD0 without value payload" + suffix);
            truncated = bytes;
            truncated.resize(parsed_end - 1u);
            checkRejected(parseDcpMetadata(truncated.data(), truncated.size()),
                          DcpParseStatus::TagValueOutOfBounds,
                          "DNG parsed value payload truncated by one byte" +
                              suffix);
        }
        // Every prefix that cuts the IFD0 directory or any parsed DCP value
        // is rejected. Prefixes that only omit the trailing payload of
        // skipped unknown tags stay accepted: those values are never read.
        for (std::size_t length = 0; length < parsed_end; ++length) {
            const DcpParseResult prefix =
                parseDcpMetadata(bytes.data(), length);
            ++g_checks;
            if (prefix.ok() || prefix.error.empty()) {
                ++g_failures;
                std::fprintf(stderr,
                             "FAIL DNG IFD0 prefix truncated to %zu bytes "
                             "(before end of parsed values at %zu) was "
                             "accepted%s\n",
                             length, parsed_end, suffix.c_str());
            }
        }
        for (std::size_t length = parsed_end; length < bytes.size();
             ++length) {
            const DcpParseResult prefix =
                parseDcpMetadata(bytes.data(), length);
            ++g_checks;
            if (!prefix.ok() || !prefix.error.empty()) {
                ++g_failures;
                std::fprintf(stderr,
                             "FAIL DNG IFD0 prefix of %zu bytes (all parsed "
                             "values complete) was rejected: %s%s\n",
                             length, prefix.error.c_str(), suffix.c_str());
            }
        }
    }
}

void testDngWithoutDcpTags()
{
    using namespace captraw::dcp;
    {
        DcpBuilder builder(false);
        builder.addTag(makeByteTag(kTagDngVersion, {1u, 4u, 0u, 0u}));
        builder.addTag(makeByteTag(kTagDngBackwardVersion, {1u, 1u, 0u, 0u}));
        builder.addTag(makeByteTag(kTagCfaPlaneColor, {0u, 1u, 2u}));
        addLongs(builder, kTagBlackLevel, {512u, 512u, 512u, 512u});
        addRationals(builder, kTagAsShotNeutral, {{1, 2}, {1, 2}, {1, 2}});
        const std::vector<std::uint8_t> bytes = builder.build();
        const DcpParseResult result =
            parseDcpMetadata(bytes.data(), bytes.size());
        checkRejected(result, DcpParseStatus::MissingRequiredTag,
                      "DNG-like IFD0 without DCP tags");
        CHECK(result.error.find("50721") != std::string::npos);
        CHECK(!result.metadata.unique_camera_model.has_value());
    }
    {
        // DCP identity tags alone are still not a profile: ColorMatrix1 is
        // the one required tag.
        DcpBuilder builder(true);
        builder.addTag(makeByteTag(kTagDngVersion, {1u, 4u, 0u, 0u}));
        builder.addTag(makeByteTag(kTagDngBackwardVersion, {1u, 1u, 0u, 0u}));
        addAscii(builder, kTagUniqueCameraModel, "CaptRAW DNG Camera");
        addAscii(builder, kTagProfileName, "No Matrix");
        const std::vector<std::uint8_t> bytes = builder.build();
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::MissingRequiredTag,
                      "DNG IFD0 with identity tags but no ColorMatrix1");
    }
}

void testDngMalformedDcpTags()
{
    using namespace captraw::dcp;
    auto parseBytes = [](const DcpBuilder& builder) {
        const std::vector<std::uint8_t> bytes = builder.build();
        return parseDcpMetadata(bytes.data(), bytes.size());
    };

    // Wrong type on ColorMatrix1 inside a DNG.
    {
        const DcpBuilder builder = buildDngIfd0(false);
        std::vector<std::uint8_t> bytes = builder.build();
        const std::size_t index = findTagIndex(builder, kTagColorMatrix1);
        CHECK(index < builder.tags().size());
        storeU16(bytes, entryOffset(index) + 2u, kTypeShort, false);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidTagType,
                      "DNG embedded ColorMatrix1 wrong type");
    }
    // Zero count on ColorMatrix1 inside a DNG.
    {
        const DcpBuilder builder = buildDngIfd0(false);
        std::vector<std::uint8_t> bytes = builder.build();
        const std::size_t index = findTagIndex(builder, kTagColorMatrix1);
        CHECK(index < builder.tags().size());
        storeU32(bytes, entryOffset(index) + 4u, 0u, false);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::InvalidTagCount,
                      "DNG embedded ColorMatrix1 zero count");
    }
    // Out-of-bounds value offset on ColorMatrix1 inside a DNG.
    {
        const DcpBuilder builder = buildDngIfd0(false);
        std::vector<std::uint8_t> bytes = builder.build();
        const std::size_t index = findTagIndex(builder, kTagColorMatrix1);
        CHECK(index < builder.tags().size());
        storeU32(bytes, entryOffset(index) + 8u,
                 static_cast<std::uint32_t>(bytes.size()), false);
        checkRejected(parseDcpMetadata(bytes.data(), bytes.size()),
                      DcpParseStatus::TagValueOutOfBounds,
                      "DNG embedded ColorMatrix1 offset at EOF");
    }
    // Duplicate DCP tag inside a DNG.
    {
        DcpBuilder builder(false);
        addDngScaffold(builder);
        addAscii(builder, kTagProfileName, "Duplicate");
        checkRejected(parseBytes(builder), DcpParseStatus::DuplicateTag,
                      "DNG duplicate ProfileName");
    }
    // Malformed embedded tone curve (NaN y).
    {
        DcpBuilder builder(false);
        addDngScaffold(builder);
        addFloats(builder, kTagProfileToneCurve,
                  {0.0f, 0.0f, 0.5f,
                   std::numeric_limits<float>::quiet_NaN(), 1.0f, 1.0f});
        const DcpParseResult result = parseBytes(builder);
        checkRejected(result, DcpParseStatus::InvalidTagValue,
                      "DNG embedded ProfileToneCurve NaN");
        CHECK(result.error.find("finite") != std::string::npos);
    }
    // Embed policy outside 0..3 inside a DNG.
    {
        DcpBuilder builder(false);
        addDngScaffold(builder);
        addLong(builder, kTagProfileEmbedPolicy, 4u);
        checkRejected(parseBytes(builder), DcpParseStatus::InvalidTagValue,
                      "DNG embedded ProfileEmbedPolicy 4");
    }
}

bool hasDcpExtension(const std::string& name)
{
    if (name.size() < 4u) {
        return false;
    }
    std::string extension = name.substr(name.size() - 4u);
    for (char& c : extension) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return extension == ".dcp";
}

void testRealProfiles(int argc, char** argv)
{
    const char* directory = nullptr;
    std::string environment_directory;
    if (argc > 1 && argv[1] != nullptr && argv[1][0] != '\0') {
        directory = argv[1];
    } else {
#ifdef _MSC_VER
        char* env_value = nullptr;
        std::size_t env_length = 0;
        if (_dupenv_s(&env_value, &env_length,
                      "CAPTRAW_DCP_PROFILES_DIR") == 0 &&
            env_value != nullptr) {
            environment_directory = env_value;
            std::free(env_value);
        }
#else
        const char* const env = std::getenv("CAPTRAW_DCP_PROFILES_DIR");
        if (env != nullptr) {
            environment_directory = env;
        }
#endif
        if (!environment_directory.empty()) {
            directory = environment_directory.c_str();
        }
    }
    if (directory == nullptr) {
        std::printf(
            "real DCP scan: skipped (pass a directory as argv[1] or set "
            "CAPTRAW_DCP_PROFILES_DIR)\n");
        return;
    }

    namespace fs = std::filesystem;
    std::error_code error;
    const fs::path root(directory);
    if (!fs::is_directory(root, error) || error) {
        ++g_checks;
        ++g_failures;
        std::fprintf(stderr, "FAIL real DCP scan: '%s' is not a directory\n",
                     directory);
        return;
    }
    std::vector<fs::path> files;
    fs::directory_iterator iterator(root, error);
    const fs::directory_iterator end;
    while (!error && iterator != end) {
        const fs::directory_entry& entry = *iterator;
        std::error_code status_error;
        const bool is_file = entry.is_regular_file(status_error);
        if (!status_error && is_file &&
            hasDcpExtension(entry.path().filename().string())) {
            files.push_back(entry.path());
        }
        iterator.increment(error);
    }
    if (error) {
        ++g_checks;
        ++g_failures;
        std::fprintf(stderr, "FAIL real DCP scan: cannot list '%s': %s\n",
                     directory, error.message().c_str());
        return;
    }
    std::sort(files.begin(), files.end());

    std::size_t total = 0u;
    std::size_t passed = 0u;
    std::size_t failed = 0u;
    for (const fs::path& path : files) {
        ++total;
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            ++failed;
            ++g_checks;
            ++g_failures;
            std::fprintf(stderr, "FAIL real DCP %s: cannot open file\n",
                         path.filename().string().c_str());
            continue;
        }
        input.seekg(0, std::ios::end);
        const std::streamoff length = input.tellg();
        if (!input || length < 0) {
            ++failed;
            ++g_checks;
            ++g_failures;
            std::fprintf(stderr, "FAIL real DCP %s: cannot read file size\n",
                         path.filename().string().c_str());
            continue;
        }
        input.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
        if (length > 0) {
            input.read(reinterpret_cast<char*>(bytes.data()),
                       static_cast<std::streamsize>(length));
            if (!input ||
                input.gcount() != static_cast<std::streamsize>(length)) {
                ++failed;
                ++g_checks;
                ++g_failures;
                std::fprintf(stderr, "FAIL real DCP %s: short read\n",
                             path.filename().string().c_str());
                continue;
            }
        }
        const captraw::dcp::DcpParseResult result =
            captraw::dcp::parseDcpMetadata(bytes.data(), bytes.size());
        ++g_checks;
        if (result.ok() && result.error.empty()) {
            ++passed;
        } else {
            ++failed;
            ++g_failures;
            std::fprintf(
                stderr, "FAIL real DCP %s: status=%d (%s): %s\n",
                path.filename().string().c_str(),
                static_cast<int>(result.status),
                captraw::dcp::dcpParseStatusMessage(result.status),
                result.error.c_str());
        }
    }
    std::printf("real DCP scan: %zu files, %zu passed, %zu failed (%s)\n",
                total, passed, failed, directory);
    ++g_checks;
    if (total == 0u) {
        ++g_failures;
        std::fprintf(stderr, "FAIL real DCP scan: directory contains no .dcp files\n");
    }
}

} // namespace

int main(int argc, char** argv)
{
    testStatusMessages();
    testInputAndHeaderRejection();
    testMinimalProfiles();
    testFullProfiles();
    testIlluminantTemperature();
    testOptionalCombinationsAndInterpolation();
    testSecondIlluminantSentinel();
    testStructureRejections();
    testValueRejections();
    testDngEmbeddedIfd0();
    testDngWithoutDcpTags();
    testDngMalformedDcpTags();
    testRealProfiles(argc, argv);

    std::printf("captraw_dcp_metadata_smoke: %d checks, %d failures\n",
                g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

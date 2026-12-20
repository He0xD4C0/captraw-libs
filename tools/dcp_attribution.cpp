// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Generates a per-file attribution manifest for DCP profiles in an extracted
// fixed ART upstream tree. It reads metadata through captraw::dcp and hashes
// the complete file bytes; DCP data itself is not embedded or redistributed
// by the generated JSON.
#include "captraw/dcp_metadata.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr const char* kCommit = "1e0e12c62e4f329d30bb5624d62a23a663ffbe6b";
constexpr const char* kTarballSha256 =
    "cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855";

void usage(std::ostream& out) {
    out << "usage: captraw_dcp_attribution --source-root <extracted ART root> "
           "[--dcp-dir data/dcpprofiles] [--out manifest.json]\n";
}

std::uint32_t rotateRight(std::uint32_t value, std::uint32_t bits) {
    return (value >> bits) | (value << (32u - bits));
}

class Sha256 {
public:
    void update(const std::uint8_t* data, std::size_t size) {
        total_bytes_ += size;
        for (std::size_t i = 0; i < size; ++i) {
            block_[block_size_++] = data[i];
            if (block_size_ == 64u) {
                compress(block_.data());
                block_size_ = 0u;
            }
        }
    }

    std::array<std::uint8_t, 32> finish() {
        const std::uint64_t bit_length = total_bytes_ * 8u;
        block_[block_size_++] = 0x80u;
        if (block_size_ > 56u) {
            while (block_size_ < 64u) block_[block_size_++] = 0u;
            compress(block_.data());
            block_size_ = 0u;
        }
        while (block_size_ < 56u) block_[block_size_++] = 0u;
        for (int i = 0; i < 8; ++i) {
            block_[56u + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>(bit_length >> (56 - i * 8));
        }
        compress(block_.data());
        std::array<std::uint8_t, 32> digest{};
        for (std::size_t i = 0; i < 8u; ++i) {
            for (std::size_t j = 0; j < 4u; ++j) {
                digest[i * 4u + j] =
                    static_cast<std::uint8_t>(state_[i] >> (24u - j * 8u));
            }
        }
        return digest;
    }

private:
    void compress(const std::uint8_t* block) {
        static constexpr std::uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
            0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
            0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
            0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
            0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
            0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        std::uint32_t w[64] = {};
        for (std::size_t i = 0; i < 16u; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4u]) << 24u) |
                   (static_cast<std::uint32_t>(block[i * 4u + 1u]) << 16u) |
                   (static_cast<std::uint32_t>(block[i * 4u + 2u]) << 8u) |
                   static_cast<std::uint32_t>(block[i * 4u + 3u]);
        }
        for (std::size_t i = 16u; i < 64u; ++i) {
            const std::uint32_t s0 =
                rotateRight(w[i - 15u], 7u) ^ rotateRight(w[i - 15u], 18u) ^
                (w[i - 15u] >> 3u);
            const std::uint32_t s1 =
                rotateRight(w[i - 2u], 17u) ^ rotateRight(w[i - 2u], 19u) ^
                (w[i - 2u] >> 10u);
            w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
        }
        std::uint32_t a = state_[0], b = state_[1], c = state_[2],
                      d = state_[3], e = state_[4], f = state_[5],
                      g = state_[6], h = state_[7];
        for (std::size_t i = 0; i < 64u; ++i) {
            const std::uint32_t s1 =
                rotateRight(e, 6u) ^ rotateRight(e, 11u) ^ rotateRight(e, 25u);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t t1 = h + s1 + ch + k[i] + w[i];
            const std::uint32_t s0 =
                rotateRight(a, 2u) ^ rotateRight(a, 13u) ^ rotateRight(a, 22u);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_{
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::array<std::uint8_t, 64> block_{};
    std::size_t block_size_ = 0u;
    std::uint64_t total_bytes_ = 0u;
};

std::string sha256Hex(const std::vector<std::uint8_t>& bytes) {
    Sha256 hash;
    hash.update(bytes.data(), bytes.size());
    const std::array<std::uint8_t, 32> digest = hash.finish();
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64u);
    for (const std::uint8_t byte : digest) {
        out.push_back(hex[byte >> 4u]);
        out.push_back(hex[byte & 0x0Fu]);
    }
    return out;
}

std::string jsonString(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 2u);
    out.push_back('"');
    for (const unsigned char ch : value) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20u) {
                    static constexpr char hex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(hex[ch >> 4u]);
                    out.push_back(hex[ch & 0x0Fu]);
                } else {
                    out.push_back(static_cast<char>(ch));
                }
        }
    }
    out.push_back('"');
    return out;
}

std::string optionalString(const std::optional<std::string>& value) {
    return value ? jsonString(*value) : "null";
}

const char* embedPolicyName(captraw::dcp::DcpEmbedPolicy policy) {
    using captraw::dcp::DcpEmbedPolicy;
    switch (policy) {
        case DcpEmbedPolicy::AllowCopying: return "AllowCopying";
        case DcpEmbedPolicy::EmbedIfUsed: return "EmbedIfUsed";
        case DcpEmbedPolicy::NeverEmbed: return "NeverEmbed";
        case DcpEmbedPolicy::NoRestrictions: return "NoRestrictions";
    }
    return "Unknown";
}

bool readFile(const fs::path& path, std::vector<std::uint8_t>& bytes,
              std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open " + path.string();
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0) {
        error = "cannot determine size " + path.string();
        return false;
    }
    in.seekg(0, std::ios::beg);
    bytes.resize(static_cast<std::size_t>(size));
    if (size > 0) {
        in.read(reinterpret_cast<char*>(bytes.data()),
                static_cast<std::streamsize>(size));
        if (!in) {
            error = "cannot read " + path.string();
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::optional<fs::path> sourceRoot;
    std::string dcpDir = "data/dcpprofiles";
    std::optional<fs::path> outPath;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            usage(std::cout);
            return 0;
        }
        if ((arg == "--source-root" || arg == "--dcp-dir" || arg == "--out") &&
            i + 1 < argc) {
            const char* value = argv[++i];
            if (arg == "--source-root") sourceRoot = fs::path(value);
            else if (arg == "--dcp-dir") dcpDir = value;
            else outPath = fs::path(value);
            continue;
        }
        usage(std::cerr);
        return 2;
    }
    if (!sourceRoot || sourceRoot->empty()) {
        usage(std::cerr);
        return 2;
    }
    std::error_code ec;
    if (!fs::is_directory(*sourceRoot, ec)) {
        std::cerr << "captraw_dcp_attribution: source root is not a directory\n";
        return 1;
    }
    const fs::path root = fs::canonical(*sourceRoot, ec);
    if (ec) {
        std::cerr << "captraw_dcp_attribution: cannot resolve source root\n";
        return 1;
    }
    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(root, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) &&
            it->path().extension() == ".dcp") {
            files.push_back(it->path());
        }
    }
    if (ec) {
        std::cerr << "captraw_dcp_attribution: directory walk failed\n";
        return 1;
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) {
        std::cerr << "captraw_dcp_attribution: no .dcp files found\n";
        return 1;
    }
    std::ostringstream out;
    out << "{\n"
        << "  \"schemaVersion\": 1,\n"
        << "  \"purpose\": \"Attribution manifest for DCP profiles in the pinned "
           "ART source tree; metadata only, DCP files are not redistributed by "
           "this manifest.\",\n"
        << "  \"upstream\": {\n"
        << "    \"project\": \"ART\",\n"
        << "    \"repository\": \"https://github.com/artraweditor/ART\",\n"
        << "    \"commit\": \"" << kCommit << "\",\n"
        << "    \"tarballUrl\": \"https://codeload.github.com/artraweditor/ART/"
           "tar.gz/" << kCommit << "\",\n"
        << "    \"tarballSha256\": \"" << kTarballSha256 << "\",\n"
        << "    \"license\": \"GPL-3.0-or-later\",\n"
        << "    \"dcpDirectory\": " << jsonString(dcpDir) << "\n"
        << "  },\n"
        << "  \"generator\": \"lib/tools/dcp_attribution.cpp\",\n"
        << "  \"profileCount\": " << files.size() << ",\n"
        << "  \"profiles\": [\n";
    for (std::size_t index = 0; index < files.size(); ++index) {
        std::vector<std::uint8_t> bytes;
        std::string error;
        if (!readFile(files[index], bytes, error)) {
            std::cerr << "captraw_dcp_attribution: " << error << "\n";
            return 1;
        }
        const captraw::dcp::DcpParseResult parsed =
            captraw::dcp::parseDcpMetadata(bytes.data(), bytes.size());
        if (!parsed.ok()) {
            std::cerr << "captraw_dcp_attribution: parse failed for "
                      << files[index].string() << ": " << parsed.error << "\n";
            return 1;
        }
        const captraw::dcp::DcpMetadata& m = parsed.metadata;
        const std::string relative = fs::relative(files[index], root, ec)
                                         .generic_string();
        if (ec) {
            std::cerr << "captraw_dcp_attribution: relative path failed\n";
            return 1;
        }
        out << "    {\"path\": " << jsonString(relative)
            << ", \"sha256\": \"" << sha256Hex(bytes) << "\""
            << ", \"profileName\": " << optionalString(m.profile_name)
            << ", \"uniqueCameraModel\": "
            << optionalString(m.unique_camera_model)
            << ", \"profileCopyright\": "
            << optionalString(m.profile_copyright);
        if (m.embed_policy) {
            out << ", \"profileEmbedPolicy\": "
                << jsonString(embedPolicyName(*m.embed_policy))
                << ", \"profileEmbedPolicyCode\": "
                << static_cast<std::uint32_t>(*m.embed_policy);
        } else {
            out << ", \"profileEmbedPolicy\": null, "
                   "\"profileEmbedPolicyCode\": null";
        }
        out << "}";
        if (index + 1u != files.size()) out << ',';
        out << "\n";
    }
    out << "  ]\n}\n";
    const std::string manifest = out.str();
    if (!outPath) {
        std::cout << manifest;
        return std::cout ? 0 : 1;
    }
    std::ofstream file(*outPath, std::ios::binary | std::ios::trunc);
    if (!file) {
        std::cerr << "captraw_dcp_attribution: cannot open output\n";
        return 1;
    }
    file.write(manifest.data(), static_cast<std::streamsize>(manifest.size()));
    file.flush();
    return file ? 0 : 1;
}

// A small JPEG encoder: baseline, 4:4:4, with an EXIF orientation tag and thumbnail. Plain C++, like dc_picture.h.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "dc_picture.h"

namespace droidcrate {

class JpegEncoder {
   public:
    // thumbnail: another JPEG, or nothing. Without `exif` there is no such block, as in a thumbnail itself.
    std::vector<uint8_t> encode(const Picture& picture, int width, int height, int quality,
                                int orientationDegrees, const std::vector<uint8_t>& thumbnail = {}, bool exif = true) {
        out_.clear();
        out_.reserve(static_cast<size_t>(width) * height / 4 + 4096);
        bits_ = 0;
        nbits_ = 0;
        buildTables(quality);
        marker(0xD8);
        if (exif) writeExif(orientationDegrees, thumbnail);
        writeQuant();
        writeFrame(width, height);
        writeHuffman();
        writeScan();

        int prevDc[3] = {0, 0, 0};
        float block[3][64];
        std::vector<uint32_t> stripe(static_cast<size_t>(width) * 8);
        for (int by = 0; by < height; by += 8) {
            for (int y = 0; y < 8; ++y) {
                picture.row(std::min(by + y, height - 1), stripe.data() + static_cast<size_t>(y) * width);
            }
            for (int bx = 0; bx < width; bx += 8) {
                for (int y = 0; y < 8; ++y) {
                    const uint32_t* line = stripe.data() + static_cast<size_t>(y) * width;
                    for (int x = 0; x < 8; ++x) {
                        const uint32_t c = line[std::min(bx + x, width - 1)];
                        block[0][y * 8 + x] = lumaOf(c) - 128.f;
                        block[1][y * 8 + x] = blueOf(c) - 128.f;
                        block[2][y * 8 + x] = redOf(c) - 128.f;
                    }
                }
                encodeBlock(block[0], quantY_, dcY_, acY_, &prevDc[0]);
                encodeBlock(block[1], quantC_, dcC_, acC_, &prevDc[1]);
                encodeBlock(block[2], quantC_, dcC_, acC_, &prevDc[2]);
            }
        }
        flushBits();
        marker(0xD9);
        return std::move(out_);
    }

   private:
    struct Huff {
        uint16_t code[256];
        uint8_t len[256];
    };

    static constexpr uint8_t kZigzag[64] = {
            0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
            41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
            30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
    static constexpr uint8_t kLumaQ[64] = {
            16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
            14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
            18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
            49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
    static constexpr uint8_t kChromaQ[64] = {
            17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99,
            99, 99, 47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
            99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};
    static constexpr uint8_t kDcYBits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
    static constexpr uint8_t kDcCBits[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
    static constexpr uint8_t kDcVals[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    static constexpr uint8_t kAcYBits[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
    static constexpr uint8_t kAcYVals[162] = {
            0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51,
            0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1,
            0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18,
            0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
            0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57,
            0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75,
            0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92,
            0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
            0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
            0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8,
            0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2,
            0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};
    static constexpr uint8_t kAcCBits[16] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
    static constexpr uint8_t kAcCVals[162] = {
            0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07,
            0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09,
            0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25,
            0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38,
            0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56,
            0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74,
            0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
            0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
            0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba,
            0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6,
            0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2,
            0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

    static void buildHuff(const uint8_t bits[16], const uint8_t* vals, Huff* h) {
        std::memset(h, 0, sizeof(*h));
        uint16_t code = 0;
        int k = 0;
        for (int len = 1; len <= 16; ++len) {
            for (int i = 0; i < bits[len - 1]; ++i) {
                h->code[vals[k]] = code++;
                h->len[vals[k]] = static_cast<uint8_t>(len);
                ++k;
            }
            code <<= 1;
        }
    }

    void buildTables(int quality) {
        quality = std::min(100, std::max(1, quality));
        const int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
        for (int i = 0; i < 64; ++i) {
            quantY_[i] = static_cast<uint8_t>(std::min(255, std::max(1, (kLumaQ[i] * scale + 50) / 100)));
            quantC_[i] = static_cast<uint8_t>(std::min(255, std::max(1, (kChromaQ[i] * scale + 50) / 100)));
        }
        buildHuff(kDcYBits, kDcVals, &dcY_);
        buildHuff(kDcCBits, kDcVals, &dcC_);
        buildHuff(kAcYBits, kAcYVals, &acY_);
        buildHuff(kAcCBits, kAcCVals, &acC_);
        if (!cosReady_) {
            for (int u = 0; u < 8; ++u) {
                const float cu = u == 0 ? std::sqrt(0.125f) : 0.5f;
                for (int x = 0; x < 8; ++x) cos_[u][x] = cu * std::cos((2 * x + 1) * u * 3.14159265f / 16.f);
            }
            cosReady_ = true;
        }
    }

    void byte(uint8_t b) { out_.push_back(b); }
    void word(uint16_t w) {
        byte(static_cast<uint8_t>(w >> 8));
        byte(static_cast<uint8_t>(w));
    }
    void marker(uint8_t m) {
        byte(0xFF);
        byte(m);
    }

    void writeExif(int degrees, const std::vector<uint8_t>& thumbnail) {
        uint16_t orientation = 1;
        switch (((degrees % 360) + 360) % 360) {
            case 90: orientation = 6; break;
            case 180: orientation = 3; break;
            case 270: orientation = 8; break;
            default: break;
        }
        marker(0xE1);
        const size_t second = 2 + 3 * 12 + 4;  // the thumbnail's IFD
        word(static_cast<uint16_t>(2 + 6 + 8 + 2 + 12 + 4 + (thumbnail.empty() ? 0 : second + thumbnail.size())));
        const uint8_t header[] = {'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8};
        for (uint8_t b : header) byte(b);
        word(1);       // one IFD0 entry
        word(0x0112);  // Orientation
        word(3);       // SHORT
        word(0);
        word(1);  // count
        word(orientation);
        word(0);
        word(0);
        word(thumbnail.empty() ? 0 : 26);  // where the next IFD is, counted from "MM"
        if (thumbnail.empty()) return;
        const uint16_t entries[3][2] = {{0x0103, 6}, {0x0201, 26 + second}, {0x0202, static_cast<uint16_t>(thumbnail.size())}};
        word(3);
        for (const auto& entry : entries) {  // it is a JPEG, where it starts, how long it is
            const bool isShort = entry[0] == 0x0103;
            word(entry[0]);
            word(isShort ? 3 : 4);
            word(0);
            word(1);
            word(isShort ? entry[1] : 0);
            word(isShort ? 0 : entry[1]);
        }
        word(0);
        word(0);
        out_.insert(out_.end(), thumbnail.begin(), thumbnail.end());
    }

    void writeQuant() {
        marker(0xDB);
        word(2 + 2 * 65);
        byte(0);
        for (int i = 0; i < 64; ++i) byte(quantY_[kZigzag[i]]);
        byte(1);
        for (int i = 0; i < 64; ++i) byte(quantC_[kZigzag[i]]);
    }

    void writeFrame(int width, int height) {
        marker(0xC0);
        word(8 + 3 * 3);
        byte(8);
        word(static_cast<uint16_t>(height));
        word(static_cast<uint16_t>(width));
        byte(3);
        const uint8_t comps[3][3] = {{1, 0x11, 0}, {2, 0x11, 1}, {3, 0x11, 1}};
        for (const auto& c : comps) {
            byte(c[0]);
            byte(c[1]);
            byte(c[2]);
        }
    }

    void writeTable(uint8_t cls, const uint8_t bits[16], const uint8_t* vals, int count) {
        byte(cls);
        for (int i = 0; i < 16; ++i) byte(bits[i]);
        for (int i = 0; i < count; ++i) byte(vals[i]);
    }

    void writeHuffman() {
        marker(0xC4);
        word(2 + (17 + 12) * 2 + (17 + 162) * 2);
        writeTable(0x00, kDcYBits, kDcVals, 12);
        writeTable(0x10, kAcYBits, kAcYVals, 162);
        writeTable(0x01, kDcCBits, kDcVals, 12);
        writeTable(0x11, kAcCBits, kAcCVals, 162);
    }

    void writeScan() {
        marker(0xDA);
        word(6 + 2 * 3);
        byte(3);
        byte(1);
        byte(0x00);
        byte(2);
        byte(0x11);
        byte(3);
        byte(0x11);
        byte(0);
        byte(63);
        byte(0);
    }

    void putBits(uint32_t value, int count) {
        bits_ = (bits_ << count) | (value & ((1u << count) - 1));
        nbits_ += count;
        while (nbits_ >= 8) {
            const uint8_t b = static_cast<uint8_t>(bits_ >> (nbits_ - 8));
            byte(b);
            if (b == 0xFF) byte(0);
            nbits_ -= 8;
        }
    }

    void flushBits() {
        if (nbits_ > 0) putBits(0x7F, 8 - nbits_);
    }

    static int category(int v) {
        v = std::abs(v);
        int n = 0;
        while (v) {
            ++n;
            v >>= 1;
        }
        return n;
    }

    void putValue(int v, int n) {
        if (n == 0) return;
        if (v < 0) v += (1 << n) - 1;
        putBits(static_cast<uint32_t>(v), n);
    }

    void encodeBlock(const float* in, const uint8_t* quant, const Huff& dc, const Huff& ac, int* prevDc) {
        float tmp[64];
        for (int y = 0; y < 8; ++y) {  // rows
            for (int u = 0; u < 8; ++u) {
                float s = 0;
                for (int x = 0; x < 8; ++x) s += cos_[u][x] * in[y * 8 + x];
                tmp[y * 8 + u] = s;
            }
        }
        int coef[64];
        for (int u = 0; u < 8; ++u) {  // columns
            for (int v = 0; v < 8; ++v) {
                float s = 0;
                for (int y = 0; y < 8; ++y) s += cos_[v][y] * tmp[y * 8 + u];
                const int natural = v * 8 + u;
                coef[natural] = static_cast<int>(std::lround(s / quant[natural]));
            }
        }
        const int diff = coef[0] - *prevDc;
        *prevDc = coef[0];
        const int dcCat = category(diff);
        putBits(dc.code[dcCat], dc.len[dcCat]);
        putValue(diff, dcCat);
        int run = 0;
        for (int i = 1; i < 64; ++i) {
            const int v = coef[kZigzag[i]];
            if (v == 0) {
                ++run;
                continue;
            }
            while (run > 15) {
                putBits(ac.code[0xF0], ac.len[0xF0]);
                run -= 16;
            }
            const int cat = category(v);
            const int symbol = (run << 4) | cat;
            putBits(ac.code[symbol], ac.len[symbol]);
            putValue(v, cat);
            run = 0;
        }
        if (run > 0) putBits(ac.code[0x00], ac.len[0x00]);
    }

    std::vector<uint8_t> out_;
    uint32_t bits_ = 0;
    int nbits_ = 0;
    uint8_t quantY_[64], quantC_[64];
    Huff dcY_, dcC_, acY_, acC_;
    float cos_[8][8];
    bool cosReady_ = false;
};

}  // namespace droidcrate

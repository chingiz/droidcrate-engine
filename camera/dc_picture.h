// What the cameras show, a row of RGBA pixels at a time: the word "droidcrate" with a line that moves,
// or a picture of the Mac's camera. Plain C++, so that it can be tried on a Mac too.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace droidcrate {

constexpr uint32_t rgba(uint32_t r, uint32_t g, uint32_t b) { return 0xFF000000u | (b << 16) | (g << 8) | r; }

// between a (0) and b (256), all four parts at once
inline uint32_t mix(uint32_t a, uint32_t b, uint32_t part) {
    const uint32_t even = (((a & 0xFF00FFu) * (256 - part) + (b & 0xFF00FFu) * part) >> 8) & 0xFF00FFu;
    const uint32_t odd = (((a >> 8) & 0xFF00FFu) * (256 - part) + ((b >> 8) & 0xFF00FFu) * part) & 0xFF00FF00u;
    return even | odd;
}

// BT.601 full range, as JPEG has it
inline uint8_t lumaOf(uint32_t c) {
    return static_cast<uint8_t>((77 * (c & 255) + 150 * ((c >> 8) & 255) + 29 * ((c >> 16) & 255) + 128) >> 8);
}
inline uint8_t part(int v) { return static_cast<uint8_t>(std::min(255, std::max(0, v))); }
inline uint8_t blueOf(uint32_t c) {
    const int r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255;
    return part((-43 * r - 85 * g + 128 * b + 32896) >> 8);
}
inline uint8_t redOf(uint32_t c) {
    const int r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255;
    return part((128 * r - 107 * g - 21 * b + 32896) >> 8);
}

class Picture {
   public:
    virtual ~Picture() = default;
    virtual void row(int y, uint32_t* out) const = 0;  // out has room for the picture's width
};

// ---------------------------------------------------------------- the word

// Its letters are lines and arcs of one thickness, in units of half the height of a small letter, y up from the baseline.
class Word {
   public:
    // How much of each pixel the word covers (0-255), for a box of this many pixels
    static std::vector<uint8_t> draw(int width, int height) {
        const float scale = std::min(width / (kWidth + 2 * kPen), height / (kTop - kBottom));
        const float left = (width / scale - kWidth) / 2, base = (height / scale - (kTop + kBottom)) / 2;
        std::vector<uint8_t> out(static_cast<size_t>(width) * height);
        for (int py = 0; py < height; ++py) {
            for (int px = 0; px < width; ++px) {
                const float x = (px + 0.5f) / scale - left, y = (height - py - 0.5f) / scale - base;
                const float inside = (kPen - distance(x, y)) * scale + 0.5f;
                out[static_cast<size_t>(py) * width + px] = static_cast<uint8_t>(255 * std::min(1.f, std::max(0.f, inside)));
            }
        }
        return out;
    }
    static constexpr float kPen = 0.21f, kWidth = 23.7f, kTop = 3.35f, kBottom = -0.35f;

   private:
    struct Stroke {
        bool arc;
        float a, b, c, d, e;  // a line from (a, b) to (c, d), or an arc around (a, b): radius c, from d to e degrees
    };
    static float distance(float x, float y) {
        static constexpr Stroke strokes[] = {
                {true, 1.0f, 1, 1, 0, 360},     {false, 2.0f, 0, 2.0f, 3, 0},                                    // d
                {false, 3.2f, 0, 3.2f, 2, 0},   {true, 4.2f, 1, 1, 55, 180},                                     // r
                {true, 6.2f, 1, 1, 0, 360},                                                                      // o
                {false, 8.3f, 0, 8.3f, 2, 0},   {false, 8.3f, 2.9f, 8.3f, 2.95f, 0},                             // i
                {true, 10.4f, 1, 1, 0, 360},    {false, 11.4f, 0, 11.4f, 3, 0},                                  // d
                {true, 13.5f, 1, 1, 48, 312},                                                                    // c
                {false, 15.3f, 0, 15.3f, 2, 0}, {true, 16.3f, 1, 1, 55, 180},                                    // r
                {true, 18.2f, 1, 1, 0, 360},    {false, 19.2f, 0, 19.2f, 2, 0},                                  // a
                {false, 20.5f, 0.6f, 20.5f, 2.9f, 0}, {true, 21.1f, 0.6f, 0.6f, 180, 285}, {false, 20.0f, 2, 21.2f, 2, 0},  // t
                {true, 22.7f, 1, 1, 0, 318},    {false, 21.7f, 1, 23.7f, 1, 0},                                  // e
        };
        float best = 1e9f;
        for (const Stroke& s : strokes) {
            float d;
            if (s.arc) {
                const float dx = x - s.a, dy = y - s.b;
                float angle = std::atan2(dy, dx) * 57.29578f;
                if (angle < 0) angle += 360;
                if (angle >= s.d && angle <= s.e) {
                    d = std::fabs(std::sqrt(dx * dx + dy * dy) - s.c);
                } else {
                    const auto end = [&](float degrees) {
                        const float t = degrees / 57.29578f;
                        return std::hypot(dx - s.c * std::cos(t), dy - s.c * std::sin(t));
                    };
                    d = std::min(end(s.d), end(s.e));
                }
            } else {
                const float vx = s.c - s.a, vy = s.d - s.b;
                const float t = std::min(1.f, std::max(0.f, ((x - s.a) * vx + (y - s.b) * vy) / (vx * vx + vy * vy)));
                d = std::hypot(x - s.a - t * vx, y - s.b - t * vy);
            }
            best = std::min(best, d);
        }
        return best;
    }
};

// Rows are in the sensor's direction, which is landscape. Apps turn the picture by the sensor's orientation (90
// degrees for the back camera, 270 for the front one), and then the word is upright on a phone. It is narrow enough
// for apps that fill a tall screen with the middle of the picture.
class Painted : public Picture {
   public:
    Painted(int width, int height, bool front)
        : w_(width), h_(height), front_(front), across_(width * 42 / 100),
          along_(static_cast<int>(across_ * (Word::kTop - Word::kBottom) / Word::kWidth) + 2),
          word_(Word::draw(across_, along_)) {}

    void frame(int number, bool blank) {  // blank: only the background, while the Mac's camera starts
        blank_ = blank;
        line_ = static_cast<int>(static_cast<int64_t>(number) * 9 * w_ / 1920 % std::max(w_, 1));
        if (front_) line_ = w_ - 1 - line_;  // downwards on the screen, like the other one
    }

    void row(int y, uint32_t* out) const override {
        std::fill(out, out + w_, front_ ? rgba(0x22, 0x28, 0x38) : rgba(0x20, 0x20, 0x20));
        if (blank_) return;
        const int half = std::max(1, w_ / 300);
        for (int x = std::max(0, line_ - half); x <= std::min(w_ - 1, line_ + half); ++x) {
            out[x] = front_ ? rgba(0x4C, 0x8D, 0xF6) : rgba(0x3D, 0xDC, 0x84);
        }
        // upright, the word is across_ wide and along_ high; here it lies on its side
        const int wx = (front_ ? y : h_ - 1 - y) - (h_ - across_) / 2;
        if (wx < 0 || wx >= across_) return;
        const int x0 = (w_ - along_) / 2;
        for (int i = 0; i < along_; ++i) {
            const int x = x0 + i;
            if (x < 0 || x >= w_) continue;
            const uint32_t covered = word_[static_cast<size_t>(front_ ? along_ - 1 - i : i) * across_ + wx];
            if (covered) out[x] = mix(out[x], rgba(0xF5, 0xF5, 0xF5), covered + (covered >> 7));
        }
    }

   private:
    const int w_, h_;
    const bool front_;
    const int across_, along_;
    const std::vector<uint8_t> word_;
    int line_ = 0;
    bool blank_ = false;
};

// ---------------------------------------------------------------- the Mac's camera

// Any picture, brought to the size that was asked for: its middle, if the shape is another one.
class Scaled : public Picture {
   public:
    Scaled(const uint32_t* from, int fromWidth, int fromHeight, int width, int height)
        : from_(from), stride_(fromWidth), w_(width), columns_(static_cast<size_t>(width)) {
        int64_t cropW = fromWidth, cropH = fromHeight;
        if (cropW * height > cropH * width) cropW = cropH * width / height;
        else cropH = cropW * height / width;
        left_ = static_cast<int>((fromWidth - cropW) / 2);
        cropW_ = static_cast<int>(cropW);
        stepY_ = (cropH << 16) / height;
        top_ = (static_cast<int64_t>(fromHeight - cropH) << 15) + stepY_ / 2 - 32768;
        last_ = fromHeight - 1;
        const int64_t stepX = (cropW << 16) / width;
        for (int x = 0; x < width; ++x) {
            columns_[x] = static_cast<uint32_t>(std::min<int64_t>((cropW - 1) << 16, std::max<int64_t>(0, stepX * x + stepX / 2 - 32768)));
        }
        line_.resize(static_cast<size_t>(cropW) + 1);
    }

    void row(int y, uint32_t* out) const override {
        const int64_t at = std::min<int64_t>(static_cast<int64_t>(last_) << 16, std::max<int64_t>(0, top_ + stepY_ * y));
        const int first = static_cast<int>(at >> 16);
        const uint32_t below = static_cast<uint32_t>(at >> 8) & 255;
        const uint32_t* a = from_ + static_cast<size_t>(first) * stride_ + left_;
        const uint32_t* b = first < last_ ? a + stride_ : a;
        for (int x = 0; x < cropW_; ++x) line_[x] = mix(a[x], b[x], below);
        line_[cropW_] = line_[cropW_ - 1];
        for (int x = 0; x < w_; ++x) {
            const uint32_t c = columns_[x];
            out[x] = mix(line_[c >> 16], line_[(c >> 16) + 1], (c >> 8) & 255) | 0xFF000000u;
        }
    }

   private:
    const uint32_t* from_;
    const int stride_, w_;
    int left_, cropW_, last_;
    int64_t top_, stepY_;
    std::vector<uint32_t> columns_;
    mutable std::vector<uint32_t> line_;
};

}  // namespace droidcrate

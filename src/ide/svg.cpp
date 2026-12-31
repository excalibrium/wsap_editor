#include "ide/svg.h"

#include <lunasvg.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <memory>

extern "C" uint8_t *wsap_svg_render(const uint8_t *data, size_t len, uint32_t *width,
                                    uint32_t *height, uint32_t limit, bool icon)
{
    if (!data || !len || !width || !height) return nullptr;
    try {
        auto doc = lunasvg::Document::loadFromData(reinterpret_cast<const char *>(data), len);
        if (!doc) return nullptr;
        float iw = doc->width(), ih = doc->height();
        if (!std::isfinite(iw) || !std::isfinite(ih) || iw <= 0 || ih <= 0) return nullptr;
        double w = *width ? *width : std::ceil(double(iw));
        double h = *height ? *height : std::ceil(double(ih));
        if (w > limit || h > limit || w > INT32_MAX / 4 || h > INT32_MAX)
            return nullptr;

        const auto cols = static_cast<int>(w), rows = static_cast<int>(h);
        if (cols <= 0 || rows <= 0 ||
            static_cast<size_t>(cols) > SIZE_MAX / 4 / static_cast<size_t>(rows))
            return nullptr;
        std::unique_ptr<uint8_t, decltype(&std::free)> pixels(
            static_cast<uint8_t *>(std::calloc(static_cast<size_t>(cols) * rows, 4)), &std::free);
        if (!pixels) return nullptr;
        lunasvg::Bitmap bitmap(pixels.get(), cols, rows, cols * 4);
        if (!bitmap.data()) return nullptr;

        // Keep a rectangular icon centered in its square slot.
        float scale = std::min(cols / iw, rows / ih);
        if (!std::isfinite(scale)) return nullptr;
        doc->render(bitmap, lunasvg::Matrix(scale, 0, 0, scale,
                    (cols - iw * scale) * .5f, (rows - ih * scale) * .5f));
        if (!icon) bitmap.convertToRGBA();
        *width = static_cast<uint32_t>(cols);
        *height = static_cast<uint32_t>(rows);
        return pixels.release();
    } catch (...) {
        // Allocation failures must not unwind through the C UI.
        return nullptr;
    }
}

#include "AnnotationLayer.hpp"
#include "../../filemanager/PathConverter.hpp"
#include <SDL_image.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dirent.h>

namespace {

constexpr int HUE_CELLS  = 24;
constexpr int HUE_CELL_W = 22;
constexpr int HUE_CELL_H = 26;
constexpr int SV_SIZE    = 112;
constexpr int OVERLAY_MAX_DIM = 2048;

constexpr float BRUSH_WIDTHS[3] = {0.0035f, 0.008f, 0.018f};
constexpr float ERASER_SCALE    = 2.6f;
constexpr Uint8 FILL_EMPTY_ALPHA = 96;

struct ToolbarLayout {
    SDL_Rect panel;
    SDL_Rect hue;
    SDL_Rect sv;
    SDL_Rect preview;
    SDL_Rect sizes[3];
    SDL_Rect eraser;
    SDL_Rect clear;
    SDL_Rect save;
    SDL_Rect fill;
    SDL_Rect undo;
};

ToolbarLayout GetToolbarLayout() {
    const int top = AnnotationLayer::TOOLBAR_TOP;
    ToolbarLayout l{};
    l.panel   = {24, top + 6, static_cast<int>(Gfx::SCREEN_WIDTH) - 48,
                 AnnotationLayer::TOOLBAR_H - 12};
    l.hue     = {60, top + 28, HUE_CELLS * HUE_CELL_W, HUE_CELL_H};
    l.sv      = {60, top + 66, SV_SIZE, SV_SIZE};
    l.preview = {190, top + 66, SV_SIZE, SV_SIZE};
    l.sizes[0] = {330, top + 94, 64, 48};
    l.sizes[1] = {402, top + 94, 64, 48};
    l.sizes[2] = {474, top + 94, 64, 48};
    l.eraser  = {560, top + 94, 176, 48};
    l.clear   = {752, top + 94, 140, 48};
    l.save    = {908, top + 94, 236, 48};
    l.fill    = {1160, top + 94, 160, 48};
    l.undo    = {1336, top + 94, 160, 48};
    return l;
}

float Clamp01(float value) {
    return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
}

SDL_Color HsvToRgb(float h, float s, float v) {
    h = std::fmod(h, 360.0f);
    if (h < 0.0f) h += 360.0f;

    const float c  = v * s;
    const float hp = h / 60.0f;
    const float x  = c * (1.0f - std::fabs(std::fmod(hp, 2.0f) - 1.0f));

    float r = 0.0f, g = 0.0f, b = 0.0f;
    if (hp < 1.0f)      { r = c; g = x; }
    else if (hp < 2.0f) { r = x; g = c; }
    else if (hp < 3.0f) { g = c; b = x; }
    else if (hp < 4.0f) { g = x; b = c; }
    else if (hp < 5.0f) { r = x; b = c; }
    else                { r = c; b = x; }

    const float m = v - c;
    return SDL_Color{
        static_cast<Uint8>(std::lround((r + m) * 255.0f)),
        static_cast<Uint8>(std::lround((g + m) * 255.0f)),
        static_cast<Uint8>(std::lround((b + m) * 255.0f)),
        255
    };
}

float DistanceToSegment(float px, float py, float x0, float y0, float x1, float y1) {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len2 = dx * dx + dy * dy;

    float t = 0.0f;
    if (len2 > 0.000001f) {
        t = ((px - x0) * dx + (py - y0) * dy) / len2;
        t = std::max(0.0f, std::min(1.0f, t));
    }

    const float ex = px - (x0 + t * dx);
    const float ey = py - (y0 + t * dy);
    return std::sqrt(ex * ex + ey * ey);
}

void BlendPixel(SDL_Surface* surface, int x, int y, SDL_Color color, float coverage) {
    if (x < 0 || y < 0 || x >= surface->w || y >= surface->h) return;

    Uint32* row = reinterpret_cast<Uint32*>(static_cast<Uint8*>(surface->pixels) +
                                            y * surface->pitch);
    SDL_PixelFormat* fmt = surface->format;

    Uint8 dr, dg, db, da;
    SDL_GetRGBA(row[x], fmt, &dr, &dg, &db, &da);

    const float srcA = coverage;
    const float dstA = da / 255.0f;
    const float outA = srcA + dstA * (1.0f - srcA);
    if (outA <= 0.0f) return;

    const float outR = (color.r * srcA + dr * dstA * (1.0f - srcA)) / outA;
    const float outG = (color.g * srcA + dg * dstA * (1.0f - srcA)) / outA;
    const float outB = (color.b * srcA + db * dstA * (1.0f - srcA)) / outA;

    row[x] = SDL_MapRGBA(fmt,
                         static_cast<Uint8>(std::lround(outR)),
                         static_cast<Uint8>(std::lround(outG)),
                         static_cast<Uint8>(std::lround(outB)),
                         static_cast<Uint8>(std::lround(outA * 255.0f)));
}

void ErasePixel(SDL_Surface* surface, int x, int y, float coverage) {
    if (x < 0 || y < 0 || x >= surface->w || y >= surface->h) return;

    Uint32* row = reinterpret_cast<Uint32*>(static_cast<Uint8*>(surface->pixels) +
                                            y * surface->pitch);
    SDL_PixelFormat* fmt = surface->format;

    Uint8 r, g, b, a;
    SDL_GetRGBA(row[x], fmt, &r, &g, &b, &a);

    const float keep = 1.0f - coverage;
    row[x] = SDL_MapRGBA(fmt, r, g, b,
                         static_cast<Uint8>(std::lround(a * keep)));
}

void DrawOutlineRect(int x, int y, int w, int h, int thickness, SDL_Color color) {
    Gfx::DrawRectFilled(x, y, w, thickness, color);
    Gfx::DrawRectFilled(x, y + h - thickness, w, thickness, color);
    Gfx::DrawRectFilled(x, y, thickness, h, color);
    Gfx::DrawRectFilled(x + w - thickness, y, thickness, h, color);
}

void FillCircleRenderer(SDL_Renderer* renderer, int cx, int cy, int radius) {
    if (radius <= 0) return;
    for (int dy = -radius; dy <= radius; dy++) {
        const int dx = static_cast<int>(std::sqrt(static_cast<float>(radius * radius - dy * dy)));
        SDL_RenderDrawLine(renderer, cx - dx, cy + dy, cx + dx, cy + dy);
    }
}

void DrawCircleOutline(SDL_Renderer* renderer, int cx, int cy, int radius, SDL_Color color) {
    if (radius <= 0) return;
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);
    constexpr int SEGMENTS = 40;
    int prevX = cx + radius;
    int prevY = cy;
    for (int i = 1; i <= SEGMENTS; i++) {
        const float angle = (2.0f * 3.14159265f * i) / SEGMENTS;
        const int nx = cx + static_cast<int>(std::lround(radius * std::cos(angle)));
        const int ny = cy + static_cast<int>(std::lround(radius * std::sin(angle)));
        SDL_RenderDrawLine(renderer, prevX, prevY, nx, ny);
        prevX = nx;
        prevY = ny;
    }
}

bool FileExists(const std::string& displayPath) {
    const std::string realPath = PathConverter::ToRealPath(displayPath);

    FILE* file = std::fopen(realPath.c_str(), "rb");
    if (file) {
        std::fclose(file);
        return true;
    }

    DIR* dir = opendir(realPath.c_str());
    if (dir) {
        closedir(dir);
        return true;
    }
    return false;
}

void DrawButton(const SDL_Rect& rect, const std::string& label, bool active) {
    Gfx::DrawRectRounded(rect.x, rect.y, rect.w, rect.h, 10,
                         active ? Gfx::COLOR_ACCENT : Gfx::COLOR_HIGHLIGHTED);
    if (active) {
        Gfx::DrawHighlightOutline(rect.x, rect.y, rect.w, rect.h, 10, 3,
                                  Gfx::COLOR_ACCENT);
    }
    Gfx::Print(rect.x + rect.w / 2, rect.y + rect.h / 2, 24,
               active ? Gfx::COLOR_BARS : Gfx::COLOR_TEXT, label, Gfx::ALIGN_CENTER);
}

}

AnnotationLayer::~AnnotationLayer() {
    if (mOverlay) {
        SDL_DestroyTexture(mOverlay);
        mOverlay = nullptr;
    }
    if (mPickerTexture) {
        SDL_DestroyTexture(mPickerTexture);
        mPickerTexture = nullptr;
    }
}

void AnnotationLayer::SetDocumentSize(int width, int height) {
    if (width == mDocW && height == mDocH) return;
    mDocW = width;
    mDocH = height;
    ClearStrokes();
}

void AnnotationLayer::UpdateColorFromHsv() {
    mColor = HsvToRgb(mHue, mSaturation, mValue);
}

void AnnotationLayer::CycleBrushSize(int delta) {
    mBrushSize = std::max(0, std::min(2, mBrushSize + delta));
}

bool AnnotationLayer::Undo() {
    if (mStrokes.empty()) return false;

    mStrokes.pop_back();
    mDrawing = false;
    mCurrent = Stroke();
    RebuildOverlay();
    return true;
}

void AnnotationLayer::DestroyOverlay() {
    if (mOverlay) {
        SDL_DestroyTexture(mOverlay);
        mOverlay = nullptr;
        mOverlayW = 0;
        mOverlayH = 0;
    }
}

void AnnotationLayer::ClearStrokes() {
    mStrokes.clear();
    mPageStrokes.erase(mPageKey);
    mCurrent = Stroke();
    mDrawing = false;
    DestroyOverlay();
}

void AnnotationLayer::SetPage(int page) {
    if (page == mPageKey) return;

    mPageStrokes[mPageKey] = std::move(mStrokes);
    mPageSizes[mPageKey] = std::make_pair(mDocW, mDocH);
    mPageKey = page;

    mStrokes.clear();
    auto stored = mPageStrokes.find(page);
    if (stored != mPageStrokes.end()) mStrokes = stored->second;

    auto size = mPageSizes.find(page);
    if (size != mPageSizes.end()) {
        mDocW = size->second.first;
        mDocH = size->second.second;
    }

    mDrawing = false;
    mCurrent = Stroke();
    DestroyOverlay();
    RebuildOverlay();
}

void AnnotationLayer::SetPageSize(int width, int height) {
    if (width <= 0 || height <= 0) return;
    mDocW = width;
    mDocH = height;
}

bool AnnotationLayer::HasAnyStrokes() const {
    if (!mStrokes.empty()) return true;
    for (const auto& entry : mPageStrokes) {
        if (!entry.second.empty()) return true;
    }
    return false;
}

std::vector<int> AnnotationLayer::AnnotatedPages() const {
    std::vector<int> pages;
    if (!mStrokes.empty()) pages.push_back(mPageKey);
    for (const auto& entry : mPageStrokes) {
        if (entry.first != mPageKey && !entry.second.empty()) {
            pages.push_back(entry.first);
        }
    }
    std::sort(pages.begin(), pages.end());
    return pages;
}

std::vector<AnnotationLayer::ExportOp> AnnotationLayer::ExportPage(int page) const {
    const std::vector<Stroke>* strokes = nullptr;
    if (page == mPageKey) {
        strokes = &mStrokes;
    } else {
        auto stored = mPageStrokes.find(page);
        if (stored != mPageStrokes.end()) strokes = &stored->second;
    }

    std::vector<ExportOp> ops;
    if (!strokes) return ops;
    ops.reserve(strokes->size());

    for (const Stroke& stroke : *strokes) {
        ExportOp op;
        op.color = stroke.color;

        if (stroke.fill) {
            if (stroke.spans.empty()) continue;
            op.fill = true;
            op.spans.reserve(stroke.spans.size());
            for (const FillSpan& span : stroke.spans) {
                op.spans.push_back(ExportSpan{span.u0, span.u1, span.v0, span.v1});
            }
        } else {
            if (stroke.points.empty()) continue;
            op.eraser = stroke.eraser;
            op.width = stroke.width;
            op.points.reserve(stroke.points.size());
            for (const Point& point : stroke.points) {
                op.points.push_back(ExportPoint{point.u, point.v});
            }
        }

        ops.push_back(std::move(op));
    }

    return ops;
}

bool AnnotationLayer::RenderPageRaster(int page, int width, int height,
                                       std::vector<Uint8>& out) const {
    if (width <= 0 || height <= 0) return false;

    const std::vector<Stroke>* strokes = nullptr;
    if (page == mPageKey) {
        strokes = &mStrokes;
    } else {
        auto stored = mPageStrokes.find(page);
        if (stored != mPageStrokes.end()) strokes = &stored->second;
    }
    if (!strokes || strokes->empty()) return false;

    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(
        0, width, height, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surface) return false;
    SDL_memset(surface->pixels, 0, static_cast<size_t>(surface->pitch) * surface->h);
    RasterizeStrokes(*strokes, surface, width, height);

    out.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    for (int y = 0; y < height; y++) {
        const Uint32* row = reinterpret_cast<const Uint32*>(
            static_cast<const Uint8*>(surface->pixels) + y * surface->pitch);
        Uint8* dst = out.data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 4;
        for (int x = 0; x < width; x++) {
            Uint8 r, g, b, a;
            SDL_GetRGBA(row[x], surface->format, &r, &g, &b, &a);
            dst[x * 4 + 0] = static_cast<Uint8>((r * a + 127) / 255);
            dst[x * 4 + 1] = static_cast<Uint8>((g * a + 127) / 255);
            dst[x * 4 + 2] = static_cast<Uint8>((b * a + 127) / 255);
            dst[x * 4 + 3] = a;
        }
    }

    SDL_FreeSurface(surface);
    return true;
}

bool AnnotationLayer::BeginStroke(int screenX, int screenY, const SDL_Rect& docRect) {
    if (mFill) return false;
    if (mDocW <= 0 || mDocH <= 0 || docRect.w <= 0 || docRect.h <= 0) return false;
    if (screenX < docRect.x || screenY < docRect.y ||
        screenX >= docRect.x + docRect.w || screenY >= docRect.y + docRect.h) {
        return false;
    }

    mCurrent = Stroke();
    mCurrent.color = mColor;
    mCurrent.width = BRUSH_WIDTHS[mBrushSize] * (mEraser ? ERASER_SCALE : 1.0f);
    mCurrent.eraser = mEraser;
    mCurrent.points.push_back(Point{
        static_cast<float>(screenX - docRect.x) / static_cast<float>(docRect.w),
        static_cast<float>(screenY - docRect.y) / static_cast<float>(docRect.h)
    });

    mDrawing = true;
    return true;
}

void AnnotationLayer::ExtendStroke(int screenX, int screenY, const SDL_Rect& docRect) {
    if (!mDrawing || docRect.w <= 0 || docRect.h <= 0) return;

    const float u = Clamp01(static_cast<float>(screenX - docRect.x) /
                            static_cast<float>(docRect.w));
    const float v = Clamp01(static_cast<float>(screenY - docRect.y) /
                            static_cast<float>(docRect.h));

    if (!mCurrent.points.empty()) {
        const Point& last = mCurrent.points.back();
        const float du = (u - last.u) * docRect.w;
        const float dv = (v - last.v) * docRect.h;
        if (du * du + dv * dv < 4.0f) return;
    }

    mCurrent.points.push_back(Point{u, v});
}

void AnnotationLayer::EndStroke() {
    if (!mDrawing) return;
    mDrawing = false;
    if (mCurrent.points.empty()) return;

    mStrokes.push_back(std::move(mCurrent));
    mCurrent = Stroke();
    RebuildOverlay();
}

bool AnnotationLayer::FillAt(int screenX, int screenY, const SDL_Rect& docRect) {
    if (mDocW <= 0 || mDocH <= 0 || docRect.w <= 0 || docRect.h <= 0) return false;
    if (screenX < docRect.x || screenY < docRect.y ||
        screenX >= docRect.x + docRect.w || screenY >= docRect.y + docRect.h) {
        return false;
    }

    const float scale = std::min(1.0f, static_cast<float>(OVERLAY_MAX_DIM) /
                                         static_cast<float>(std::max(mDocW, mDocH)));
    const int width  = std::max(1, static_cast<int>(mDocW * scale));
    const int height = std::max(1, static_cast<int>(mDocH * scale));

    SDL_Surface* mask = SDL_CreateRGBSurfaceWithFormat(
        0, width, height, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!mask) return false;
    SDL_memset(mask->pixels, 0, static_cast<size_t>(mask->pitch) * mask->h);
    RasterizeSurface(mask, width, height);

    const int seedX = std::max(0, std::min(width - 1,
        static_cast<int>(static_cast<float>(screenX - docRect.x) /
                         static_cast<float>(docRect.w) * width)));
    const int seedY = std::max(0, std::min(height - 1,
        static_cast<int>(static_cast<float>(screenY - docRect.y) /
                         static_cast<float>(docRect.h) * height)));

    const Uint32* pixels = static_cast<const Uint32*>(mask->pixels);
    const int stride = static_cast<int>(mask->pitch / 4);

    auto alphaAt = [pixels, stride](int x, int y) {
        return static_cast<Uint8>((pixels[y * stride + x] >> 24) & 0xff);
    };

    // Tapping directly on ink has nothing to fill.
    if (alphaAt(seedX, seedY) >= FILL_EMPTY_ALPHA) {
        SDL_FreeSurface(mask);
        return false;
    }

    std::vector<Uint8> visited(static_cast<size_t>(width) * height, 0);
    auto isOpen = [&visited, &alphaAt, width](int x, int y) {
        return !visited[static_cast<size_t>(y) * width + x] &&
               alphaAt(x, y) < FILL_EMPTY_ALPHA;
    };

    Stroke fill;
    fill.color = mColor;
    fill.fill = true;

    std::vector<int> stack;
    stack.reserve(1024);
    stack.push_back(seedX);
    stack.push_back(seedY);

    while (!stack.empty()) {
        const int y = stack.back(); stack.pop_back();
        const int x = stack.back(); stack.pop_back();
        if (!isOpen(x, y)) continue;

        int left = x;
        while (left > 0 && isOpen(left - 1, y)) left--;
        int right = x;
        while (right < width - 1 && isOpen(right + 1, y)) right++;

        for (int i = left; i <= right; i++) {
            visited[static_cast<size_t>(y) * width + i] = 1;
        }

        fill.spans.push_back(FillSpan{
            static_cast<float>(left) / static_cast<float>(width),
            static_cast<float>(right + 1) / static_cast<float>(width),
            static_cast<float>(y) / static_cast<float>(height),
            static_cast<float>(y + 1) / static_cast<float>(height)
        });

        for (int ny = y - 1; ny <= y + 1; ny += 2) {
            if (ny < 0 || ny >= height) continue;
            int i = left;
            while (i <= right) {
                while (i <= right && !isOpen(i, ny)) i++;
                if (i > right) break;
                stack.push_back(i);
                stack.push_back(ny);
                while (i <= right && isOpen(i, ny)) i++;
            }
        }
    }

    SDL_FreeSurface(mask);

    if (fill.spans.empty()) return false;

    mStrokes.push_back(std::move(fill));
    mDrawing = false;
    mCurrent = Stroke();
    RebuildOverlay();
    return true;
}

void AnnotationLayer::RasterizeSegment(SDL_Surface* surface, float x0, float y0,
                                       float x1, float y1, float width,
                                       SDL_Color color, bool eraser) {
    const float radius = std::max(0.6f, width * 0.5f);
    const float reach  = radius + 1.0f;

    const int minX = static_cast<int>(std::floor(std::min(x0, x1) - reach));
    const int maxX = static_cast<int>(std::ceil(std::max(x0, x1) + reach));
    const int minY = static_cast<int>(std::floor(std::min(y0, y1) - reach));
    const int maxY = static_cast<int>(std::ceil(std::max(y0, y1) + reach));

    for (int y = minY; y <= maxY; y++) {
        for (int x = minX; x <= maxX; x++) {
            const float distance = DistanceToSegment(x + 0.5f, y + 0.5f, x0, y0, x1, y1);
            float coverage = radius - distance + 0.5f;
            if (coverage <= 0.0f) continue;
            if (coverage > 1.0f) coverage = 1.0f;

            if (eraser) {
                ErasePixel(surface, x, y, coverage);
            } else {
                BlendPixel(surface, x, y, color, coverage * (color.a / 255.0f));
            }
        }
    }
}

void AnnotationLayer::RasterizeSurface(SDL_Surface* surface, int width, int height) const {
    RasterizeStrokes(mStrokes, surface, width, height);
}

void AnnotationLayer::RasterizeStrokes(const std::vector<Stroke>& strokes,
                                       SDL_Surface* surface, int width, int height) const {
    if (!surface || width <= 0 || height <= 0) return;

    for (const Stroke& stroke : strokes) {
        if (stroke.fill) {
            for (const FillSpan& span : stroke.spans) {
                const int x0 = std::max(0, static_cast<int>(std::floor(span.u0 * width)));
                const int x1 = std::min(width, static_cast<int>(std::ceil(span.u1 * width)));
                const int y0 = std::max(0, static_cast<int>(std::floor(span.v0 * height)));
                const int y1 = std::min(height, static_cast<int>(std::ceil(span.v1 * height)));
                if (x1 <= x0 || y1 <= y0) continue;

                for (int y = y0; y < y1; y++) {
                    Uint32* row = reinterpret_cast<Uint32*>(
                        static_cast<Uint8*>(surface->pixels) + y * surface->pitch);
                    for (int x = x0; x < x1; x++) {
                        row[x] = SDL_MapRGBA(surface->format, stroke.color.r,
                                             stroke.color.g, stroke.color.b, 255);
                    }
                }
            }
            continue;
        }

        const float strokeWidth = stroke.width * static_cast<float>(width);

        if (stroke.points.size() == 1) {
            const Point& p = stroke.points[0];
            const float px = p.u * width;
            const float py = p.v * height;
            RasterizeSegment(surface, px, py, px, py, strokeWidth, stroke.color, stroke.eraser);
            continue;
        }

        for (size_t i = 1; i < stroke.points.size(); i++) {
            const Point& a = stroke.points[i - 1];
            const Point& b = stroke.points[i];
            RasterizeSegment(surface,
                             a.u * width, a.v * height,
                             b.u * width, b.v * height,
                             strokeWidth, stroke.color, stroke.eraser);
        }
    }
}

void AnnotationLayer::RebuildOverlay() {
    DestroyOverlay();

    if (mStrokes.empty() || mDocW <= 0 || mDocH <= 0) return;

    const float scale = std::min(1.0f, static_cast<float>(OVERLAY_MAX_DIM) /
                                         static_cast<float>(std::max(mDocW, mDocH)));
    const int width  = std::max(1, static_cast<int>(mDocW * scale));
    const int height = std::max(1, static_cast<int>(mDocH * scale));

    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(
        0, width, height, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surface) return;

    SDL_memset(surface->pixels, 0, static_cast<size_t>(surface->pitch) * surface->h);
    RasterizeSurface(surface, width, height);

    mOverlay = SDL_CreateTextureFromSurface(Gfx::GetRenderer(), surface);
    SDL_FreeSurface(surface);

    if (mOverlay) {
        SDL_SetTextureBlendMode(mOverlay, SDL_BLENDMODE_BLEND);
        mOverlayW = width;
        mOverlayH = height;
    }
}

void AnnotationLayer::EnsurePickerTexture() {
    if (mPickerTexture && std::fabs(mPickerHue - mHue) < 0.01f) return;

    if (mPickerTexture) {
        SDL_DestroyTexture(mPickerTexture);
        mPickerTexture = nullptr;
    }

    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(
        0, SV_SIZE, SV_SIZE, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surface) return;

    for (int y = 0; y < SV_SIZE; y++) {
        Uint32* row = reinterpret_cast<Uint32*>(static_cast<Uint8*>(surface->pixels) +
                                                y * surface->pitch);
        const float value = 1.0f - static_cast<float>(y) / static_cast<float>(SV_SIZE - 1);
        for (int x = 0; x < SV_SIZE; x++) {
            const float saturation = static_cast<float>(x) /
                                     static_cast<float>(SV_SIZE - 1);
            SDL_Color c = HsvToRgb(mHue, saturation, value);
            row[x] = SDL_MapRGBA(surface->format, c.r, c.g, c.b, 255);
        }
    }

    mPickerTexture = SDL_CreateTextureFromSurface(Gfx::GetRenderer(), surface);
    SDL_FreeSurface(surface);
    mPickerHue = mHue;
}

void AnnotationLayer::SetStatus(const std::string& text) {
    mStatus = text;
    mStatusUntil = SDL_GetTicks() + 5000;
}

bool AnnotationLayer::HandleToolbarTap(int screenX, int screenY) {
    const ToolbarLayout l = GetToolbarLayout();
    auto inside = [](const SDL_Rect& r, int x, int y) {
        return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
    };

    if (!inside(l.panel, screenX, screenY)) return false;

    mPickMode = 0;

    if (inside(l.hue, screenX, screenY)) {
        mPickMode = 1;
        int index = (screenX - l.hue.x) / HUE_CELL_W;
        index = std::max(0, std::min(HUE_CELLS - 1, index));
        mHue = index * (360.0f / HUE_CELLS);
        UpdateColorFromHsv();
        mEraser = false;
        mFill = false;
    } else if (inside(l.sv, screenX, screenY)) {
        mPickMode = 2;
        mSaturation = Clamp01(static_cast<float>(screenX - l.sv.x) /
                              static_cast<float>(SV_SIZE - 1));
        mValue = 1.0f - Clamp01(static_cast<float>(screenY - l.sv.y) /
                                static_cast<float>(SV_SIZE - 1));
        UpdateColorFromHsv();
        mEraser = false;
        mFill = false;
    } else if (inside(l.preview, screenX, screenY)) {
        mEraser = false;
        mFill = false;
    } else if (inside(l.sizes[0], screenX, screenY)) {
        mBrushSize = 0;
    } else if (inside(l.sizes[1], screenX, screenY)) {
        mBrushSize = 1;
    } else if (inside(l.sizes[2], screenX, screenY)) {
        mBrushSize = 2;
    } else if (inside(l.eraser, screenX, screenY)) {
        mEraser = !mEraser;
        if (mEraser) mFill = false;
    } else if (inside(l.fill, screenX, screenY)) {
        mFill = !mFill;
        if (mFill) mEraser = false;
    } else if (inside(l.undo, screenX, screenY)) {
        Undo();
    } else if (inside(l.clear, screenX, screenY)) {
        ClearStrokes();
        SetStatus("Annotations cleared");
    } else if (inside(l.save, screenX, screenY)) {
        if (!HasAnyStrokes()) {
            SetStatus("Nothing to save");
        } else {
            std::string saved;
            const bool ok = mSaveHandler ? mSaveHandler(saved) : SaveCopy(saved);
            if (ok) {
                const size_t slash = saved.find_last_of('/');
                SetStatus("Saved " + saved.substr(slash == std::string::npos ? 0 : slash + 1));
            } else {
                SetStatus("Save failed");
            }
        }
    }

    return true;
}

void AnnotationLayer::DrawToolbar() {
    const ToolbarLayout l = GetToolbarLayout();

    Gfx::DrawPanel(l.panel.x, l.panel.y, l.panel.w, l.panel.h, 16, 3);

    for (int i = 0; i < HUE_CELLS; i++) {
        SDL_Color c = HsvToRgb(i * (360.0f / HUE_CELLS), 1.0f, 1.0f);
        Gfx::DrawRectFilled(l.hue.x + i * HUE_CELL_W, l.hue.y,
                            HUE_CELL_W, HUE_CELL_H, c);
    }
    {
        int selected = static_cast<int>(std::lround(mHue / (360.0f / HUE_CELLS)));
        selected = std::max(0, std::min(HUE_CELLS - 1, selected));
        DrawOutlineRect(l.hue.x + selected * HUE_CELL_W, l.hue.y,
                        HUE_CELL_W, HUE_CELL_H, 3, Gfx::COLOR_WHITE);
    }

    EnsurePickerTexture();
    if (mPickerTexture) {
        SDL_RenderCopy(Gfx::GetRenderer(), mPickerTexture, nullptr, &l.sv);
    }
    DrawOutlineRect(l.sv.x, l.sv.y, l.sv.w, l.sv.h, 2, Gfx::COLOR_WHITE);

    {
        const int markerX = l.sv.x + static_cast<int>(std::lround(mSaturation * (SV_SIZE - 1)));
        const int markerY = l.sv.y + static_cast<int>(std::lround((1.0f - mValue) * (SV_SIZE - 1)));
        Gfx::DrawRectFilled(markerX - 8, markerY - 8, 16, 16, Gfx::COLOR_BLACK);
        Gfx::DrawRectFilled(markerX - 6, markerY - 6, 12, 12, Gfx::COLOR_WHITE);
    }

    Gfx::DrawRectFilled(l.preview.x, l.preview.y, l.preview.w, l.preview.h, mColor);
    DrawOutlineRect(l.preview.x, l.preview.y, l.preview.w, l.preview.h,
                    3, Gfx::COLOR_WHITE);

    Gfx::Print(330, l.sizes[0].y - 26, 22, Gfx::COLOR_ALT_TEXT, "Brush");

    static const char* SIZE_LABELS[3] = {"S", "M", "L"};
    for (int i = 0; i < 3; i++) {
        DrawButton(l.sizes[i], SIZE_LABELS[i], !mEraser && !mFill && mBrushSize == i);
    }

    DrawButton(l.eraser, "Eraser", mEraser);
    DrawButton(l.clear, "Clear", false);
    DrawButton(l.save, "Save Copy", false);
    DrawButton(l.fill, "Fill", mFill);
    DrawButton(l.undo, "Undo", false);

    if (!mStatus.empty() && SDL_GetTicks() < mStatusUntil) {
        Gfx::Print(1180, 152 + AnnotationLayer::TOOLBAR_TOP, 24, Gfx::COLOR_TEXT,
                   Gfx::TruncateToWidth(mStatus, 26, 640),
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_TOP);
    }
}

void AnnotationLayer::DragToolbar(int screenX, int screenY) {
    if (mPickMode == 0) return;

    const ToolbarLayout l = GetToolbarLayout();
    if (mPickMode == 1) {
        int index = (screenX - l.hue.x) / HUE_CELL_W;
        index = std::max(0, std::min(HUE_CELLS - 1, index));
        mHue = index * (360.0f / HUE_CELLS);
        UpdateColorFromHsv();
        mEraser = false;
    } else if (mPickMode == 2) {
        mSaturation = Clamp01(static_cast<float>(screenX - l.sv.x) /
                              static_cast<float>(SV_SIZE - 1));
        mValue = 1.0f - Clamp01(static_cast<float>(screenY - l.sv.y) /
                                static_cast<float>(SV_SIZE - 1));
        UpdateColorFromHsv();
        mEraser = false;
    }
}

void AnnotationLayer::DrawOverlay(const SDL_Rect& docRect) {
    if (mOverlay) {
        SDL_RenderCopy(Gfx::GetRenderer(), mOverlay, nullptr, &docRect);
    }

    if (!mDrawing || mCurrent.points.empty()) return;

    SDL_Renderer* renderer = Gfx::GetRenderer();
    const int radius = std::max(1, static_cast<int>(
        std::lround(mCurrent.width * docRect.w * 0.5f)));

    auto toScreen = [&docRect](const Point& p, int& sx, int& sy) {
        sx = docRect.x + static_cast<int>(std::lround(p.u * docRect.w));
        sy = docRect.y + static_cast<int>(std::lround(p.v * docRect.h));
    };

    if (mCurrent.eraser) {
        int sx, sy;
        toScreen(mCurrent.points.back(), sx, sy);
        DrawCircleOutline(renderer, sx, sy, radius, Gfx::COLOR_FIXED_WHITE);
        return;
    }

    SDL_SetRenderDrawColor(renderer, mCurrent.color.r, mCurrent.color.g,
                           mCurrent.color.b, 255);

    int prevX = 0, prevY = 0;
    for (size_t i = 0; i < mCurrent.points.size(); i++) {
        int sx, sy;
        toScreen(mCurrent.points[i], sx, sy);
        if (i > 0) {
            SDL_RenderDrawLine(renderer, prevX, prevY, sx, sy);
        }
        FillCircleRenderer(renderer, sx, sy, radius);
        prevX = sx;
        prevY = sy;
    }
}

void AnnotationLayer::DrawPointerRing(int screenX, int screenY,
                                     const SDL_Rect& docRect) const {
    SDL_Renderer* renderer = Gfx::GetRenderer();

    int radius = 14;
    if (!mFill && docRect.w > 0) {
        const float width = BRUSH_WIDTHS[mBrushSize] * (mEraser ? ERASER_SCALE : 1.0f);
        radius = std::max(3, static_cast<int>(std::lround(width * docRect.w * 0.5f)));
    }

    DrawCircleOutline(renderer, screenX, screenY, radius,
                      mEraser ? Gfx::COLOR_FIXED_WHITE : mColor);
    // A centre dot keeps the thinnest brush visible.
    FillCircleRenderer(renderer, screenX, screenY, 1);
}

bool AnnotationLayer::SaveCopy(std::string& savedDisplayPath) {
    if (mStrokes.empty() || mSourcePath.empty()) return false;

    std::string dir;
    std::string name;
    const size_t slash = mSourcePath.find_last_of('/');
    if (slash == std::string::npos) {
        dir = "/";
        name = mSourcePath;
    } else {
        dir = mSourcePath.substr(0, slash + 1);
        name = mSourcePath.substr(slash + 1);
    }

    std::string base = name;
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        base = name.substr(0, dot);
    }

    std::string candidate = base + "_annotated.png";
    for (int counter = 2; counter < 1000 && FileExists(dir + candidate); counter++) {
        candidate = base + "_annotated(" + std::to_string(counter) + ").png";
    }
    if (FileExists(dir + candidate)) return false;

    const std::string realSource = PathConverter::ToRealPath(mSourcePath);
    const std::string displayDest = dir + candidate;
    const std::string realDest = PathConverter::ToRealPath(displayDest);

    SDL_Surface* loaded = IMG_Load(realSource.c_str());
    if (!loaded) return false;

    SDL_Surface* image = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_ARGB8888, 0);
    SDL_FreeSurface(loaded);
    if (!image) return false;

    SDL_Surface* overlay = SDL_CreateRGBSurfaceWithFormat(
        0, image->w, image->h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!overlay) {
        SDL_FreeSurface(image);
        return false;
    }
    SDL_memset(overlay->pixels, 0, static_cast<size_t>(overlay->pitch) * overlay->h);
    RasterizeSurface(overlay, overlay->w, overlay->h);

    for (int y = 0; y < image->h; y++) {
        Uint32* overRow = reinterpret_cast<Uint32*>(static_cast<Uint8*>(overlay->pixels) +
                                                    y * overlay->pitch);
        Uint32* imgRow  = reinterpret_cast<Uint32*>(static_cast<Uint8*>(image->pixels) +
                                                    y * image->pitch);
        for (int x = 0; x < image->w; x++) {
            Uint8 sr, sg, sb, sa;
            SDL_GetRGBA(overRow[x], overlay->format, &sr, &sg, &sb, &sa);
            if (sa == 0) continue;

            Uint8 dr, dg, db, da;
            SDL_GetRGBA(imgRow[x], image->format, &dr, &dg, &db, &da);

            const float alpha = sa / 255.0f;
            const Uint8 r = static_cast<Uint8>(std::lround(sr * alpha + dr * (1.0f - alpha)));
            const Uint8 g = static_cast<Uint8>(std::lround(sg * alpha + dg * (1.0f - alpha)));
            const Uint8 b = static_cast<Uint8>(std::lround(sb * alpha + db * (1.0f - alpha)));

            imgRow[x] = SDL_MapRGBA(image->format, r, g, b, 255);
        }
    }

    const bool ok = IMG_SavePNG(image, realDest.c_str()) == 0;

    SDL_FreeSurface(overlay);
    SDL_FreeSurface(image);

    if (ok) {
        savedDisplayPath = displayDest;
        mSavedCopy = true;
    }
    return ok;
}

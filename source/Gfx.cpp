#include "Gfx.hpp"
#include <SDL_ttf.h>
#include <coreinit/memory.h>
#include <whb/log.h>
#include <cmath>
#include <map>
#include <tuple>
#include <vector>

namespace Gfx {
    static SDL_Window *sWindow = nullptr;
    static SDL_Renderer *sRenderer = nullptr;
    static TTF_Font *sFont = nullptr;
    static std::map<int, TTF_Font*> sIconFontBySize;
    static std::map<std::tuple<int, int, int>, SDL_Texture*> sShapeTextures;

    struct ColorKey {
        int      size;
        SDL_Color color;

        bool operator<(const ColorKey &other) const {
            if (size != other.size) return size < other.size;
            if (color.r != other.color.r) return color.r < other.color.r;
            if (color.g != other.color.g) return color.g < other.color.g;
            if (color.b != other.color.b) return color.b < other.color.b;
            return color.a < other.color.a;
        }
    };

    struct GradientKey {
        int      height;
        SDL_Color top;
        SDL_Color bottom;

        bool operator<(const GradientKey &other) const {
            if (height != other.height) return height < other.height;
            if (top.r != other.top.r) return top.r < other.top.r;
            if (top.g != other.top.g) return top.g < other.top.g;
            if (top.b != other.top.b) return top.b < other.top.b;
            if (top.a != other.top.a) return top.a < other.top.a;
            if (bottom.r != other.bottom.r) return bottom.r < other.bottom.r;
            if (bottom.g != other.bottom.g) return bottom.g < other.bottom.g;
            if (bottom.b != other.bottom.b) return bottom.b < other.bottom.b;
            return bottom.a < other.bottom.a;
        }
    };

    static std::map<ColorKey, SDL_Texture *>    sCornerTextures;
    static std::map<GradientKey, SDL_Texture *> sGradientTextures;

    static uint32_t PackColor(SDL_Color color) {
        return (static_cast<uint32_t>(color.a) << 24)
             | (static_cast<uint32_t>(color.r) << 16)
             | (static_cast<uint32_t>(color.g) << 8)
             | static_cast<uint32_t>(color.b);
    }
    static void *sFontData = nullptr;
    static uint32_t sFontSize = 0;
    static float sPointerTilt = 0.0f;

    struct TextCacheValue {
        SDL_Texture* texture = nullptr;
        int width = 0;
        int height = 0;
    };

    struct TextCacheKey {
        int size = 0;
        std::string text;
        SDL_Color color;

        bool operator<(const TextCacheKey& other) const {
            if (size != other.size) return size < other.size;
            if (text != other.text) return text < other.text;
            if (color.r != other.color.r) return color.r < other.color.r;
            if (color.g != other.color.g) return color.g < other.color.g;
            if (color.b != other.color.b) return color.b < other.color.b;
            return color.a < other.color.a;
        }
    };

    static std::map<TextCacheKey, TextCacheValue> sTextCache;
    static std::map<int, TTF_Font*> sFontBySize;

    static TTF_Font* GetFontForSize(int size) {
        auto it = sFontBySize.find(size);
        if (it != sFontBySize.end()) return it->second;
        if (!sFontData) return nullptr;

        TTF_Font* font = TTF_OpenFontRW(SDL_RWFromMem(sFontData, sFontSize), 0, size);
        if (!font) return nullptr;

        sFontBySize[size] = font;
        return font;
    }

    static const TextCacheValue* GetCachedText(int size, const std::string& text, SDL_Color color) {
        TextCacheKey key{size, text, color};
        auto it = sTextCache.find(key);
        if (it != sTextCache.end()) {
            return &it->second;
        }

        if (text.empty()) {
            return nullptr;
        }

        TTF_Font* font = GetFontForSize(size);
        if (!font) {
            return nullptr;
        }

        SDL_Surface *surface = TTF_RenderUTF8_Blended(font, text.c_str(), color);
        if (!surface) {
            return nullptr;
        }

        SDL_Texture *texture = SDL_CreateTextureFromSurface(sRenderer, surface);
        if (!texture) {
            SDL_FreeSurface(surface);
            return nullptr;
        }

        TextCacheValue value;
        value.texture = texture;
        value.width = surface->w;
        value.height = surface->h;
        SDL_FreeSurface(surface);

        auto [insertIt, _] = sTextCache.emplace(std::move(key), value);
        return &insertIt->second;
    }

    static void ClearTextCache() {
        for (auto& [_, value] : sTextCache) {
            SDL_DestroyTexture(value.texture);
        }
        sTextCache.clear();
    }


    static Theme sCurrentTheme = Theme::Cafe;

    Theme GetTheme() {
        return sCurrentTheme;
    }

    void SetTheme(Theme theme) {
        sCurrentTheme = theme;
        if (theme == Theme::Black) {
            COLOR_BACKGROUND     = {0x00, 0x00, 0x00, 0xff};
            COLOR_ALT_BACKGROUND = {0x0c, 0x0c, 0x0c, 0xff};
            COLOR_HIGHLIGHTED    = {0x24, 0x24, 0x24, 0xff};
            COLOR_TEXT           = {0xf8, 0xf8, 0xf8, 0xff};
            COLOR_ALT_TEXT       = {0xa8, 0xa8, 0xa8, 0xff};
            COLOR_BARS           = {0x18, 0x18, 0x18, 0xff};
            COLOR_ACCENT         = {0x5a, 0x5a, 0x5a, 0xff};
            COLOR_HIDDEN         = {0x80, 0x80, 0x80, 0xff};
            COLOR_BAR_BOTTOM_TOP = {0x10, 0x10, 0x10, 0xff};
            COLOR_BAR_BOTTOM_BOT = {0x00, 0x00, 0x00, 0xff};
            COLOR_WHITE          = {0xff, 0xff, 0xff, 0xff};
        } else if (theme == Theme::White) {
            COLOR_BACKGROUND     = {0xff, 0xff, 0xff, 0xff};
            COLOR_ALT_BACKGROUND = {0xf0, 0xf0, 0xf0, 0xff};
            COLOR_HIGHLIGHTED    = {0xd6, 0xd6, 0xd6, 0xff};
            COLOR_TEXT           = {0x18, 0x18, 0x18, 0xff};
            COLOR_ALT_TEXT       = {0x55, 0x55, 0x55, 0xff};
            COLOR_BARS           = {0xe8, 0xe8, 0xe8, 0xff};
            COLOR_ACCENT         = {0x8c, 0x8c, 0x8c, 0xff};
            COLOR_HIDDEN         = {0x8a, 0x8a, 0x8a, 0xff};
            COLOR_BAR_BOTTOM_TOP = {0xf4, 0xf4, 0xf4, 0xff};
            COLOR_BAR_BOTTOM_BOT = {0xd8, 0xd8, 0xd8, 0xff};
            COLOR_WHITE          = {0x18, 0x18, 0x18, 0xff};
        } else {
            COLOR_BACKGROUND     = {0xd4, 0xa5, 0x74, 0xff};
            COLOR_ALT_BACKGROUND = {0xc9, 0x9a, 0x6a, 0xff};
            COLOR_HIGHLIGHTED    = {0x8b, 0x5a, 0x3c, 0xff};
            COLOR_TEXT           = {0xf8, 0xf8, 0xf8, 0xff};
            COLOR_ALT_TEXT       = {0xe0, 0xd0, 0xc0, 0xff};
            COLOR_BARS           = {0x5c, 0x3d, 0x2e, 0xff};
            COLOR_ACCENT         = {0xd4, 0xa5, 0x74, 0xff};
            COLOR_HIDDEN         = {0xbf, 0xbf, 0xbf, 0xff};
            COLOR_BAR_BOTTOM_TOP = {0x3a, 0x26, 0x1a, 0xff};
            COLOR_BAR_BOTTOM_BOT = {0x28, 0x18, 0x10, 0xff};
            COLOR_WHITE          = {0xff, 0xff, 0xff, 0xff};
        }
    }

    bool Init() {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0) {
            return false;
        }

        if (TTF_Init() < 0) {
            SDL_Quit();
            return false;
        }

        sWindow = SDL_CreateWindow("CafeXplorer", 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, 0);
        if (!sWindow) {
            TTF_Quit();
            SDL_Quit();
            return false;
        }

        sRenderer = SDL_CreateRenderer(sWindow, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!sRenderer) {
            SDL_DestroyWindow(sWindow);
            TTF_Quit();
            SDL_Quit();
            return false;
        }

        SDL_SetRenderDrawBlendMode(sRenderer, SDL_BLENDMODE_BLEND);
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");

        if (OSGetSharedData(OS_SHAREDDATATYPE_FONT_STANDARD, 0, &sFontData, &sFontSize)) {
            sFont = GetFontForSize(32);
        }

        return true;
    }

    void Shutdown() {
        for (auto& [key, fnt] : sFontBySize) TTF_CloseFont(fnt);
        sFontBySize.clear();
        sFont = nullptr;

        for (auto& [key, fnt] : sIconFontBySize) TTF_CloseFont(fnt);
        sIconFontBySize.clear();
        for (auto& [key, tex] : sShapeTextures) SDL_DestroyTexture(tex);
        sShapeTextures.clear();
        for (auto& [key, tex] : sCornerTextures) SDL_DestroyTexture(tex);
        sCornerTextures.clear();
        for (auto& [key, tex] : sGradientTextures) SDL_DestroyTexture(tex);
        sGradientTextures.clear();
        ClearTextCache();

        if (sRenderer) {
            SDL_DestroyRenderer(sRenderer);
            sRenderer = nullptr;
        }

        if (sWindow) {
            SDL_DestroyWindow(sWindow);
            sWindow = nullptr;
        }

        TTF_Quit();

        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
    }

    void Clear(SDL_Color color) {
        SDL_SetRenderDrawColor(sRenderer, color.r, color.g, color.b, color.a);
        SDL_RenderClear(sRenderer);
    }

    void Render() {
        SDL_RenderPresent(sRenderer);
    }

    void DrawRectFilled(int x, int y, int w, int h, SDL_Color color) {
        SDL_Rect rect = {x, y, w, h};
        SDL_SetRenderDrawColor(sRenderer, color.r, color.g, color.b, color.a);
        SDL_RenderFillRect(sRenderer, &rect);
    }

    static SDL_Texture *GetCornerTexture(int radius, SDL_Color color) {
        ColorKey key{radius, color};
        auto     found = sCornerTextures.find(key);
        if (found != sCornerTextures.end()) {
            return found->second;
        }

        SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, radius, radius, 32,
                                                               SDL_PIXELFORMAT_ARGB8888);
        if (!surface) {
            return nullptr;
        }

        const uint32_t packed = PackColor(color);
        const int      pitch  = surface->pitch / 4;
        uint32_t      *pixels = static_cast<uint32_t *>(surface->pixels);

        for (int y = 0; y < radius; y++) {
            for (int x = 0; x < radius; x++) {

                int covered = 0;
                for (int sy = 0; sy < 2; sy++) {
                    for (int sx = 0; sx < 2; sx++) {
                        const float px = static_cast<float>(x) + 0.25f + 0.5f * static_cast<float>(sx);
                        const float py = static_cast<float>(y) + 0.25f + 0.5f * static_cast<float>(sy);
                        const float dx = static_cast<float>(radius) - px;
                        const float dy = static_cast<float>(radius) - py;
                        if (dx * dx + dy * dy <= static_cast<float>(radius * radius)) {
                            covered++;
                        }
                    }
                }

                if (covered == 0) {
                    pixels[y * pitch + x] = 0;
                } else if (covered == 4) {
                    pixels[y * pitch + x] = packed;
                } else {
                    SDL_Color part = color;
                    part.a = static_cast<uint8_t>((static_cast<uint32_t>(color.a) *
                                                   static_cast<uint32_t>(covered)) / 4u);
                    pixels[y * pitch + x] = PackColor(part);
                }
            }
        }

        SDL_Texture *texture = SDL_CreateTextureFromSurface(sRenderer, surface);
        SDL_FreeSurface(surface);
        if (!texture) {
            return nullptr;
        }
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);

        sCornerTextures[key] = texture;
        return texture;
    }

    void DrawRectGradient(int x, int y, int w, int h, SDL_Color topColor, SDL_Color bottomColor) {
        if (w <= 0 || h <= 0) return;

        GradientKey key{h, topColor, bottomColor};
        auto        found = sGradientTextures.find(key);
        if (found == sGradientTextures.end()) {
            SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, 1, h, 32,
                                                                  SDL_PIXELFORMAT_ARGB8888);
            if (!surface) return;

            const int pitch  = surface->pitch / 4;
            uint32_t *pixels = static_cast<uint32_t *>(surface->pixels);
            for (int i = 0; i < h; i++) {
                const float f = static_cast<float>(i) / static_cast<float>(h);
                SDL_Color c = {
                    static_cast<uint8_t>(topColor.r + (bottomColor.r - topColor.r) * f),
                    static_cast<uint8_t>(topColor.g + (bottomColor.g - topColor.g) * f),
                    static_cast<uint8_t>(topColor.b + (bottomColor.b - topColor.b) * f),
                    static_cast<uint8_t>(topColor.a + (bottomColor.a - topColor.a) * f)
                };
                pixels[i * pitch] = PackColor(c);
            }

            SDL_Texture *texture = SDL_CreateTextureFromSurface(sRenderer, surface);
            SDL_FreeSurface(surface);
            if (!texture) return;
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);

            found = sGradientTextures.emplace(key, texture).first;
        }

        SDL_Rect target{x, y, w, h};
        SDL_RenderCopy(sRenderer, found->second, nullptr, &target);
    }

    void DrawRectRounded(int x, int y, int w, int h, int radius, SDL_Color color) {
        if (w <= 0 || h <= 0) return;

        int r = radius;
        if (r < 0) r = 0;
        if (r * 2 > w) r = w / 2;
        if (r * 2 > h) r = h / 2;

        SDL_SetRenderDrawColor(sRenderer, color.r, color.g, color.b, color.a);
        SDL_Rect rects[3] = {
            {x + r,          y,         w - 2 * r, h},
            {x,              y + r,     r,         h - 2 * r},
            {x + w - r,      y + r,     r,         h - 2 * r}
        };
        SDL_RenderFillRects(sRenderer, rects, 3);

        if (r <= 0) return;

        SDL_Texture *corner = GetCornerTexture(r, color);
        if (!corner) return;

        const SDL_Rect source{0, 0, r, r};
        SDL_Rect topLeft{x, y, r, r};
        SDL_Rect topRight{x + w - r, y, r, r};
        SDL_Rect bottomLeft{x, y + h - r, r, r};
        SDL_Rect bottomRight{x + w - r, y + h - r, r, r};

        SDL_RenderCopy(sRenderer, corner, &source, &topLeft);
        SDL_RenderCopyEx(sRenderer, corner, &source, &topRight, 0.0, nullptr, SDL_FLIP_HORIZONTAL);
        SDL_RenderCopyEx(sRenderer, corner, &source, &bottomLeft, 0.0, nullptr, SDL_FLIP_VERTICAL);
        SDL_RenderCopyEx(sRenderer, corner, &source, &bottomRight, 0.0, nullptr,
                         static_cast<SDL_RendererFlip>(SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL));
    }

    static constexpr int ICON_SS = 4;

    enum class ShapeKind { Folder, File, Disc, Gamepad, Music, Play, Reel, Coffee, CoffeeAlt };

    static bool InRect(float u, float v, float x0, float y0, float x1, float y1) {
        return u >= x0 && u <= x1 && v >= y0 && v <= y1;
    }

    static bool InEllipse(float u, float v, float cx, float cy, float rx, float ry) {
        const float dx = (u - cx) / rx;
        const float dy = (v - cy) / ry;
        return dx * dx + dy * dy <= 1.0f;
    }

    static bool FolderShape(float u, float v) {
        if (InRect(u, v, 0.10f, 0.12f, 0.44f, 0.30f)) return true; // tab
        if (InRect(u, v, 0.10f, 0.26f, 0.90f, 0.36f)) return true; // back
        if (InRect(u, v, 0.10f, 0.40f, 0.90f, 0.88f)) return true; // front
        return false;
    }

    static bool FileShape(float u, float v) {
        if (!InRect(u, v, 0.24f, 0.10f, 0.76f, 0.90f)) return false;
        if ((v - 0.10f) / 0.24f < (u - 0.56f) / 0.20f) return false;
        if (InRect(u, v, 0.34f, 0.44f, 0.66f, 0.50f)) return false;
        if (InRect(u, v, 0.34f, 0.57f, 0.66f, 0.63f)) return false;
        if (InRect(u, v, 0.34f, 0.70f, 0.56f, 0.76f)) return false;
        return true;
    }

    static bool RoundedRectShape(float u, float v, float x0, float y0, float x1, float y1,
                                 float radius) {
        if (u < x0 || u > x1 || v < y0 || v > y1) return false;
        const float cx = u < x0 + radius ? x0 + radius : (u > x1 - radius ? x1 - radius : u);
        const float cy = v < y0 + radius ? y0 + radius : (v > y1 - radius ? y1 - radius : v);
        const float dx = u - cx;
        const float dy = v - cy;
        return dx * dx + dy * dy <= radius * radius;
    }

    static bool DiscShape(float u, float v) {
        const float dx = u - 0.5f;
        const float dy = v - 0.5f;
        const float radius = std::sqrt(dx * dx + dy * dy);
        if (radius > 0.47f) return false;
        if (radius < 0.13f) return false;
        if (radius > 0.38f && radius < 0.42f) return false;
        return true;
    }

    static bool GamepadShape(float u, float v) {
        if (!RoundedRectShape(u, v, 0.03f, 0.19f, 0.97f, 0.81f, 0.11f)) return false;
        if (RoundedRectShape(u, v, 0.26f, 0.285f, 0.74f, 0.715f, 0.025f)) return false;
        if (InEllipse(u, v, 0.145f, 0.36f, 0.055f, 0.055f)) return false;
        if (RoundedRectShape(u, v, 0.115f, 0.50f, 0.175f, 0.68f, 0.008f)) return false;
        if (RoundedRectShape(u, v, 0.085f, 0.56f, 0.205f, 0.62f, 0.008f)) return false;
        if (InEllipse(u, v, 0.855f, 0.36f, 0.055f, 0.055f)) return false;
        static constexpr float BUTTON_X[4] = { 0.855f, 0.855f, 0.795f, 0.915f };
        static constexpr float BUTTON_Y[4] = { 0.54f, 0.66f, 0.60f, 0.60f };
        for (int i = 0; i < 4; i++) {
            if (InEllipse(u, v, BUTTON_X[i], BUTTON_Y[i], 0.032f, 0.032f)) return false;
        }
        return true;
    }

    static bool MusicShape(float u, float v) {
        if (InEllipse(u, v, 0.30f, 0.72f, 0.22f, 0.16f)) return true;
        if (InRect(u, v, 0.44f, 0.12f, 0.53f, 0.78f)) return true;
        if (u >= 0.53f && u <= 0.88f) {
            const float top = 0.12f + (u - 0.53f) * 0.571f;
            const float bottom = 0.46f - (u - 0.53f) * 0.400f;
            if (v >= top && v <= bottom) return true;
        }
        return false;
    }

    static bool PlayShape(float u, float v) {
        constexpr float LEFT = 0.22f;
        constexpr float RIGHT = 0.86f;
        constexpr float TIP_Y = 0.50f;
        if (u < LEFT || u > RIGHT) return false;

        const float reach = (u - LEFT) / (RIGHT - LEFT);
        const float halfHeight = 0.36f * (1.0f - reach);
        return v >= TIP_Y - halfHeight && v <= TIP_Y + halfHeight;
    }

    static bool ReelShape(float u, float v) {
        const float dx = u - 0.5f;
        const float dy = v - 0.5f;
        const float radius = std::sqrt(dx * dx + dy * dy);
        if (radius > 0.47f) return false;
        if (radius < 0.09f) return false;
        static constexpr float HOLE_DIST = 0.265f;
        static constexpr float HOLE_RADIUS = 0.10f;
        static constexpr float HOLE_ANGLES[4] = { 0.0f, 1.5707963f, 3.1415927f, 4.7123890f };
        for (float angle : HOLE_ANGLES) {
            const float hdx = u - (0.5f + HOLE_DIST * std::cos(angle));
            const float hdy = v - (0.5f + HOLE_DIST * std::sin(angle));
            if (hdx * hdx + hdy * hdy <= HOLE_RADIUS * HOLE_RADIUS) return false;
        }
        return true;
    }

    static bool SteamWisp(float u, float v, float baseU, float top, float bottom,
                          float halfWidth, float lean, bool alt) {
        if (v < top || v > bottom) return false;
        constexpr float TWO_PI = 6.2831853f;
        const float rise    = (v - top) / (bottom - top);
        const float phase   = alt ? 3.1415927f : 0.0f;
        const float amplitude = 0.040f * (0.20f + 0.80f * rise);
        const float centerU   = baseU + lean * rise + amplitude * std::sin(rise * TWO_PI + phase);
        const float halfWide  = halfWidth * (1.0f - 0.55f * rise);
        return u >= centerU - halfWide && u <= centerU + halfWide;
    }

    static bool CoffeeShape(float u, float v, float lean, bool alt) {
        if (InEllipse(u, v, 0.46f, 0.88f, 0.44f, 0.08f)) return true;
        if (SteamWisp(u, v, 0.32f, 0.10f, 0.32f, 0.03f, lean, alt)) return true;
        if (SteamWisp(u, v, 0.46f, 0.03f, 0.30f, 0.03f, lean, alt)) return true;
        if (SteamWisp(u, v, 0.60f, 0.10f, 0.32f, 0.03f, lean, alt)) return true;

        const float hdx = u - 0.72f;
        const float hdy = v - 0.60f;
        const float handleRadius = std::sqrt(hdx * hdx + hdy * hdy);
        if (u > 0.66f && v > 0.44f && v < 0.80f &&
            handleRadius > 0.11f && handleRadius < 0.19f) {
            return true;
        }

        if (v >= 0.42f && v <= 0.82f) {
            const float t = (v - 0.42f) / 0.40f;
            if (u >= 0.20f + 0.04f * t && u <= 0.70f - 0.04f * t) return true;
        }

        if (InRect(u, v, 0.14f, 0.38f, 0.74f, 0.45f)) return true;

        return false;
    }

    static bool ShapeContains(ShapeKind kind, float u, float v, float lean) {
        switch (kind) {
            case ShapeKind::Folder: return FolderShape(u, v);
            case ShapeKind::File:   return FileShape(u, v);
            case ShapeKind::Disc:   return DiscShape(u, v);
            case ShapeKind::Gamepad: return GamepadShape(u, v);
            case ShapeKind::Music:  return MusicShape(u, v);
            case ShapeKind::Play:   return PlayShape(u, v);
            case ShapeKind::Reel:   return ReelShape(u, v);
            case ShapeKind::Coffee: return CoffeeShape(u, v, lean, false);
            case ShapeKind::CoffeeAlt: return CoffeeShape(u, v, lean, true);
        }
        return false;
    }

    static SDL_Texture* BuildShapeTexture(int size, ShapeKind kind, int angleDeg) {
        const int res = size * ICON_SS;
        const int samples = ICON_SS * ICON_SS;

        const float radians = static_cast<float>(angleDeg) * 0.01745329252f;
        const float cosA = std::cos(radians);
        const float sinA = std::sin(radians);
        constexpr float STEAM_LEAN = 0.22f;
        const float steamLean = sinA * STEAM_LEAN;

        std::vector<uint8_t> coverage(res * res, 0);
        for (int py = 0; py < res; py++) {
            for (int px = 0; px < res; px++) {
                float u = ((float)px + 0.5f) / (float)res;
                float v = ((float)py + 0.5f) / (float)res;
                if (angleDeg != 0) {
                    const float du = u - 0.5f;
                    const float dv = v - 0.5f;
                    u = 0.5f + du * cosA + dv * sinA;
                    v = 0.5f - du * sinA + dv * cosA;
                }
                if (ShapeContains(kind, u, v, steamLean)) {
                    coverage[py * res + px] = 0xff;
                }
            }
        }

        SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_ARGB8888);
        if (!surface) return nullptr;

        Uint32* pixels = (Uint32*)surface->pixels;
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                int sum = 0;
                for (int sy = 0; sy < ICON_SS; sy++) {
                    for (int sx = 0; sx < ICON_SS; sx++) {
                        sum += coverage[(y * ICON_SS + sy) * res + (x * ICON_SS + sx)];
                    }
                }
                pixels[y * size + x] = 0x00ffffffu | ((Uint32)(sum / samples) << 24);
            }
        }

        SDL_Texture* texture = SDL_CreateTextureFromSurface(sRenderer, surface);
        SDL_FreeSurface(surface);
        if (!texture) return nullptr;

        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        return texture;
    }

    static void DrawShapeIcon(int x, int y, int size, SDL_Color color, ShapeKind kind, AlignFlags align,
                              double angleDeg = 0.0) {
        if (size <= 0) return;

        const int angleKey = static_cast<int>(std::lround(angleDeg / 3.0)) * 3;
        auto key = std::make_tuple(size, static_cast<int>(kind), angleKey);
        auto it = sShapeTextures.find(key);
        if (it == sShapeTextures.end()) {
            SDL_Texture* texture = BuildShapeTexture(size, kind, angleKey);
            if (!texture) return;
            it = sShapeTextures.emplace(key, texture).first;
        }

        SDL_Texture* texture = it->second;
        SDL_SetTextureColorMod(texture, color.r, color.g, color.b);
        SDL_SetTextureAlphaMod(texture, color.a);

        if (align & ALIGN_HORIZONTAL) x -= size / 2;
        else if (align & ALIGN_RIGHT) x -= size;
        if (align & ALIGN_VERTICAL) y -= size / 2;
        else if (align & ALIGN_BOTTOM) y -= size;

        SDL_Rect dstRect = {x, y, size, size};
        SDL_RenderCopy(sRenderer, texture, nullptr, &dstRect);
    }

    void DrawFolderIcon(int x, int y, int size, SDL_Color color, AlignFlags align) {
        DrawShapeIcon(x, y, size, color, ShapeKind::Folder, align);
    }

    void DrawFileIcon(int x, int y, int size, SDL_Color color, AlignFlags align) {
        DrawShapeIcon(x, y, size, color, ShapeKind::File, align);
    }

    void DrawDiscIcon(int x, int y, int size, SDL_Color color, AlignFlags align) {
        DrawShapeIcon(x, y, size, color, ShapeKind::Disc, align);
    }

    void DrawGamepadIcon(int x, int y, int size, SDL_Color color, AlignFlags align) {
        DrawShapeIcon(x, y, size, color, ShapeKind::Gamepad, align);
    }

    void DrawMusicIcon(int x, int y, int size, SDL_Color color, AlignFlags align) {
        DrawShapeIcon(x, y, size, color, ShapeKind::Music, align);
    }

    void DrawPlayIcon(int x, int y, int size, SDL_Color color, AlignFlags align) {
        DrawShapeIcon(x, y, size, color, ShapeKind::Play, align);
    }

    void DrawReelIcon(int x, int y, int size, SDL_Color color, AlignFlags align) {
        DrawShapeIcon(x, y, size, color, ShapeKind::Reel, align);
    }

    void DrawCoffeeIcon(int x, int y, int size, SDL_Color color, AlignFlags align) {
        DrawShapeIcon(x, y, size, color, ShapeKind::Coffee, align);
    }

    void DrawPointerCursor(int x, int y) {
        DrawPointerCursor(x, y, sPointerTilt);
    }

    void DrawPointerCursor(int x, int y, float tiltDeg) {
        constexpr int    SIZE     = 48;
        constexpr Uint32 FRAME_MS = 250;
        const bool       altFrame = (SDL_GetTicks() / FRAME_MS) % 2 != 0;
        const ShapeKind  kind     = altFrame ? ShapeKind::CoffeeAlt : ShapeKind::Coffee;
        const double     tilt     = static_cast<double>(tiltDeg);
        DrawShapeIcon(x + 2, y + 2, SIZE, SDL_Color{0, 0, 0, 110}, kind, ALIGN_CENTER, tilt);
        DrawShapeIcon(x, y, SIZE, COLOR_FIXED_WHITE, kind, ALIGN_CENTER, tilt);
    }

    void SetPointerTilt(float degrees) {
        sPointerTilt = degrees;
    }

    void PointerSmoother::Reset() {
        mX = mY = mTargetX = mTargetY = 0.0f;
        mTiltDeg = 0.0f;
        mPrimed  = false;
    }

    void PointerSmoother::Update(int rawX, int rawY, float rawTiltDeg, int& outX, int& outY,
                                 float& outTiltDeg) {
        constexpr float DEAD_ZONE   = 8.0f;
        constexpr float FOLLOW      = 0.5f;
        constexpr float TILT_FOLLOW = 0.2f;

        const float rx = static_cast<float>(rawX);
        const float ry = static_cast<float>(rawY);

        if (!mPrimed) {
            mPrimed  = true;
            mX = mTargetX = rx;
            mY = mTargetY = ry;
            mTiltDeg = rawTiltDeg;
        } else {
            const float dx = rx - mTargetX;
            const float dy = ry - mTargetY;
            if (dx * dx + dy * dy >= DEAD_ZONE * DEAD_ZONE) {
                mTargetX = rx;
                mTargetY = ry;
            }
            mX += (mTargetX - mX) * FOLLOW;
            mY += (mTargetY - mY) * FOLLOW;
            float delta = rawTiltDeg - mTiltDeg;
            while (delta > 180.0f) delta -= 360.0f;
            while (delta < -180.0f) delta += 360.0f;
            mTiltDeg += delta * TILT_FOLLOW;
            while (mTiltDeg > 180.0f) mTiltDeg -= 360.0f;
            while (mTiltDeg < -180.0f) mTiltDeg += 360.0f;
        }

        outX = static_cast<int>(mX + 0.5f);
        outY = static_cast<int>(mY + 0.5f);
        outTiltDeg = mTiltDeg;
    }

    void DrawPanel(int x, int y, int w, int h, int radius, int borderWidth) {
        DrawRectRounded(x, y, w, h, radius, COLOR_HIGHLIGHTED);

        const int innerRadius = radius - borderWidth;
        DrawRectRounded(x + borderWidth, y + borderWidth,
                        w - 2 * borderWidth, h - 2 * borderWidth,
                        innerRadius > 0 ? innerRadius : 0, COLOR_ALT_BACKGROUND);
    }

    void DrawRoundedOutline(int x, int y, int w, int h, int radius, SDL_Color color,
                            int thickness, SDL_Color innerColor) {
        DrawRectRounded(x, y, w, h, radius, color);

        const int innerRadius = radius - thickness;
        DrawRectRounded(x + thickness, y + thickness,
                        w - 2 * thickness, h - 2 * thickness,
                        innerRadius > 0 ? innerRadius : 0, innerColor);
    }

    namespace {
        struct WheelRgb { float r, g, b; };

        WheelRgb LerpRgb(const WheelRgb& a, const WheelRgb& b, float t) {
            return {a.r + (b.r - a.r) * t,
                    a.g + (b.g - a.g) * t,
                    a.b + (b.b - a.b) * t};
        }

        SDL_Color ToColor(const WheelRgb& c, uint8_t alpha = 0xff) {
            return {static_cast<uint8_t>(c.r + 0.5f),
                    static_cast<uint8_t>(c.g + 0.5f),
                    static_cast<uint8_t>(c.b + 0.5f), alpha};
        }

        struct HighlightWheel {
            WheelRgb c[4];
            float rot;
        };

        HighlightWheel MakeHighlightWheel() {
            constexpr float TURN_MS = 6000.0f;
            constexpr float PULSE_LAG = 0.2f;
            const uint32_t ms  = SDL_GetTicks();
            const float    rot = std::fmod(static_cast<float>(ms), TURN_MS) / TURN_MS;
            const float    pulseA = (std::cos(6.2831853f * 4.0f * rot) + 1.0f) * 0.5f;
            const float    pulseB =
                (std::cos(6.2831853f * (4.0f * rot - PULSE_LAG)) + 1.0f) * 0.5f;

            WheelRgb c0, c1, c2, c3;
            WheelRgb deep1, deep3;
            if (sCurrentTheme == Theme::Black) {
                c0 = {0xff, 0xff, 0xff};
                c1 = {0xe8, 0xea, 0xef};
                c2 = {0x8a, 0x8e, 0x99};
                c3 = {0xd8, 0xdc, 0xe4};
                deep1 = {0x92, 0x97, 0xa4};
                deep3 = {0x70, 0x74, 0x80};
            } else if (sCurrentTheme == Theme::White) {
                c0 = {0x14, 0x14, 0x16};
                c1 = {0x78, 0x78, 0x80};
                c2 = {0x30, 0x30, 0x34};
                c3 = {0x8a, 0x8a, 0x92};
                deep1 = {0x3c, 0x3c, 0x42};
                deep3 = {0x52, 0x52, 0x5a};
            } else {
                c0 = {0xff, 0xcf, 0x8a};
                c1 = {0xff, 0xf3, 0xdf};
                c2 = {0xe6, 0xa1, 0x5f};
                c3 = {0xff, 0xe4, 0xc4};
                deep1 = {0xe8, 0xcf, 0xa8};
                deep3 = {0xef, 0xc4, 0x94};
            }

            HighlightWheel w;
            w.c[0] = c0;
            w.c[1] = LerpRgb(c1, deep1, pulseA);
            w.c[2] = c2;
            w.c[3] = LerpRgb(c3, deep3, pulseB);
            w.rot  = rot;
            return w;
        }

        WheelRgb WheelAt(const HighlightWheel& w, float s) {
            s -= w.rot;
            s -= std::floor(s);
            const float seg = s * 4.0f;
            const int   i   = static_cast<int>(seg) & 3;
            const float f   = seg - std::floor(seg);
            return LerpRgb(w.c[(i + 3) & 3], w.c[i], f);
        }

        struct RingMesh {
            SDL_Vertex vertices[512];
            int        indices[768];
            int        vertexCount = 0;
            int        indexCount  = 0;

            int AddVertex(float x, float y, const WheelRgb& c) {
                if (vertexCount >= 512) return 0;
                SDL_Vertex& v = vertices[vertexCount];
                v.position.x  = x;
                v.position.y  = y;
                v.color       = ToColor(c);
                v.tex_coord.x = 0.0f;
                v.tex_coord.y = 0.0f;
                return vertexCount++;
            }

            void AddQuad(int a, int b, int c, int d) {
                if (indexCount + 6 > 768) return;
                indices[indexCount++] = a;
                indices[indexCount++] = b;
                indices[indexCount++] = c;
                indices[indexCount++] = a;
                indices[indexCount++] = c;
                indices[indexCount++] = d;
            }
        };

        float LerpF(float a, float b, float t) {
            return a + (b - a) * t;
        }
    }

    void DrawHighlightOutline(int x, int y, int w, int h, int radius,
                              int thickness, SDL_Color innerColor) {
        if (w <= 0 || h <= 0 || thickness <= 0) return;

        int r = radius;
        if (r < 0) r = 0;
        if (r * 2 > w) r = w / 2;
        if (r * 2 > h) r = h / 2;
        int t = thickness;
        if (t * 2 > w) t = w / 2;
        if (t * 2 > h) t = h / 2;
        if (t <= 0) return;

        const int innerRadius = r - t > 0 ? r - t : 0;
        if (innerColor.a > 0) {
            DrawRectRounded(x + t, y + t, w - 2 * t, h - 2 * t, innerRadius, innerColor);
        }

        const HighlightWheel wheel = MakeHighlightWheel();
        RingMesh mesh;

        const float xo = static_cast<float>(x);
        const float yo = static_cast<float>(y);
        const float x1 = xo + w;
        const float y1 = yo + h;
        const float xi = xo + t;
        const float yi = yo + t;
        const float xj = x1 - t;
        const float yj = y1 - t;
        const float ro = static_cast<float>(r);
        const float ri = static_cast<float>(innerRadius);

        const float ocxL = xo + ro, ocxR = x1 - ro;
        const float ocyT = yo + ro, ocyB = y1 - ro;
        const float icxL = xi + ri, icxR = xj - ri;
        const float icyT = yi + ri, icyB = yj - ri;

        struct Side {
            float ax, ay, bx, by;
            float iax, iay, ibx, iby;
            float s0, s1;
        };
        const Side sides[4] = {
            {ocxL, yo, ocxR, yo, icxL, yi, icxR, yi, 0.00f, 0.25f},
            {x1, ocyT, x1, ocyB, xj, icyT, xj, icyB, 0.25f, 0.50f},
            {ocxR, y1, ocxL, y1, icxR, yj, icxL, yj, 0.50f, 0.75f},
            {xo, ocyB, xo, ocyT, xi, icyB, xi, icyT, 0.75f, 1.00f}
        };
        constexpr int SIDE_STEPS = 16;
        for (const Side& side : sides) {
            for (int k = 0; k < SIDE_STEPS; k++) {
                const float u0 = static_cast<float>(k) / SIDE_STEPS;
                const float u1 = static_cast<float>(k + 1) / SIDE_STEPS;
                const float s0 = LerpF(side.s0, side.s1, u0);
                const float s1 = LerpF(side.s0, side.s1, u1);
                const WheelRgb c0 = WheelAt(wheel, s0);
                const WheelRgb c1 = WheelAt(wheel, s1);
                int a = mesh.AddVertex(LerpF(side.ax, side.bx, u0),
                                       LerpF(side.ay, side.by, u0), c0);
                int b = mesh.AddVertex(LerpF(side.ax, side.bx, u1),
                                       LerpF(side.ay, side.by, u1), c1);
                int c = mesh.AddVertex(LerpF(side.iax, side.ibx, u1),
                                       LerpF(side.iay, side.iby, u1), c1);
                int d = mesh.AddVertex(LerpF(side.iax, side.ibx, u0),
                                       LerpF(side.iay, side.iby, u0), c0);
                mesh.AddQuad(a, b, c, d);
            }
        }

        struct Corner {
            float ocx, ocy, icx, icy;
            float a0, a1;
            float s;
        };
        const float PI = 3.14159265f;
        const Corner corners[4] = {
            {ocxL, ocyT, icxL, icyT, PI, PI * 1.5f, 0.00f},
            {ocxR, ocyT, icxR, icyT, PI * 1.5f, PI * 2.0f, 0.25f},
            {ocxR, ocyB, icxR, icyB, 0.0f, PI * 0.5f, 0.50f},
            {ocxL, ocyB, icxL, icyB, PI * 0.5f, PI, 0.75f},
        };
        constexpr int CORNER_STEPS = 8;
        for (const Corner& corner : corners) {
            const WheelRgb color = WheelAt(wheel, corner.s);
            if (r <= 0) continue;
            for (int k = 0; k < CORNER_STEPS; k++) {
                const float u0 = static_cast<float>(k) / CORNER_STEPS;
                const float u1 = static_cast<float>(k + 1) / CORNER_STEPS;
                const float a0 = LerpF(corner.a0, corner.a1, u0);
                const float a1 = LerpF(corner.a0, corner.a1, u1);
                const float co0 = std::cos(a0), so0 = std::sin(a0);
                const float co1 = std::cos(a1), so1 = std::sin(a1);
                int a = mesh.AddVertex(corner.ocx + ro * co0, corner.ocy + ro * so0, color);
                int b = mesh.AddVertex(corner.ocx + ro * co1, corner.ocy + ro * so1, color);
                int c = mesh.AddVertex(corner.icx + ri * co1, corner.icy + ri * so1, color);
                int d = mesh.AddVertex(corner.icx + ri * co0, corner.icy + ri * so0, color);
                mesh.AddQuad(a, b, c, d);
            }
        }

        if (SDL_RenderGeometry(sRenderer, nullptr, mesh.vertices, mesh.vertexCount,
                               mesh.indices, mesh.indexCount) != 0) {
            DrawRectRounded(x, y, w, h, r, ToColor(WheelAt(wheel, 0.0f)));
            DrawRectRounded(x + t, y + t, w - 2 * t, h - 2 * t, innerRadius, innerColor);
        }
    }

    void Print(int x, int y, int size, SDL_Color color, const std::string& text, AlignFlags align) {
        if (!sFont || text.empty()) return;

        const TextCacheValue* cached = GetCachedText(size, text, color);
        if (!cached || !cached->texture) return;

        int w = cached->width;
        int h = cached->height;

        // Apply alignment
        if (align & ALIGN_HORIZONTAL) {
            x -= w / 2;
        } else if (align & ALIGN_RIGHT) {
            x -= w;
        }

        if (align & ALIGN_VERTICAL) {
            y -= h / 2;
        } else if (align & ALIGN_BOTTOM) {
            y -= h;
        }

        SDL_Rect dstRect = {x, y, w, h};
        SDL_RenderCopy(sRenderer, cached->texture, nullptr, &dstRect);
    }

    static TTF_Font* GetIconFontForSize(int size) {
        auto it = sIconFontBySize.find(size);
        if (it != sIconFontBySize.end()) return it->second;
        if (!sFontData) return nullptr;
        TTF_Font* f = TTF_OpenFontRW(SDL_RWFromMem(sFontData, sFontSize), 0, size);
        if (f) sIconFontBySize[size] = f;
        return f;
    }

    void PrintIcon(int x, int y, int size, SDL_Color color, const std::string& text, AlignFlags align) {
        TTF_Font* font = GetIconFontForSize(size);
        if (!font || text.empty()) return;

        SDL_Surface* surface = TTF_RenderUTF8_Blended(font, text.c_str(), color);
        if (!surface) return;

        SDL_Texture* texture = SDL_CreateTextureFromSurface(sRenderer, surface);
        int w = surface->w, h = surface->h;
        SDL_FreeSurface(surface);
        if (!texture) return;

        if (align & ALIGN_HORIZONTAL) x -= w / 2;
        else if (align & ALIGN_RIGHT) x -= w;
        if (align & ALIGN_VERTICAL)   y -= h / 2;
        else if (align & ALIGN_BOTTOM) y -= h;

        SDL_Rect dst = {x, y, w, h};
        SDL_RenderCopy(sRenderer, texture, nullptr, &dst);
        SDL_DestroyTexture(texture);
    }

    int GetIconTextWidth(int size, const std::string& text) {
        TTF_Font* font = GetIconFontForSize(size);
        if (!font || text.empty()) return 0;
        int w = 0;
        TTF_SizeUTF8(font, text.c_str(), &w, nullptr);
        return w;
    }

    int GetTextWidth(int size, const std::string& text) {
        if (text.empty()) return 0;

        static std::map<std::pair<int, std::string>, int> sWidthCache;

        const auto key = std::make_pair(size, text);
        auto it = sWidthCache.find(key);
        if (it != sWidthCache.end()) return it->second;

        TTF_Font* font = GetFontForSize(size);
        int w = 0;
        if (font) TTF_SizeUTF8(font, text.c_str(), &w, nullptr);
        sWidthCache.emplace(key, w);
        return w;
    }

    int GetTextHeight(int size, const std::string& text) {
        TTF_Font* font = GetFontForSize(size);
        if (!font || text.empty()) return 0;
        int h = 0;
        TTF_SizeUTF8(font, text.c_str(), nullptr, &h);
        return h;
    }

    std::string TruncateToWidth(const std::string& text, int size, int maxWidth) {
        if (maxWidth <= 0 || text.empty() || GetTextWidth(size, text) <= maxWidth) {
            return text;
        }

        std::string truncated;
        for (size_t i = 0; i < text.size(); i++) {
            truncated += text[i];
            if (GetTextWidth(size, truncated + "...") > maxWidth) {
                truncated.pop_back();
                return truncated + "...";
            }
        }
        return text;
    }

    SDL_Renderer* GetRenderer() {
        return sRenderer;
    }

    SDL_Window* GetWindow() {
        return sWindow;
    }
}


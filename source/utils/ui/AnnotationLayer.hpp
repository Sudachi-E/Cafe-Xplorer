#pragma once

#include "../../Gfx.hpp"
#include <SDL.h>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class AnnotationLayer {
public:
    ~AnnotationLayer();

    void SetDocumentSize(int width, int height);
    void SetSourceDisplayPath(const std::string& path) { mSourcePath = path; }

    bool IsEmpty() const { return mStrokes.empty(); }
    bool HasUnsavedStrokes() const { return !mStrokes.empty(); }
    void ClearStrokes();
    bool Undo();

    void SetEraser(bool eraser) { mEraser = eraser; if (eraser) mFill = false; }
    bool IsEraser() const { return mEraser; }
    void SetFill(bool fill) { mFill = fill; if (fill) mEraser = false; }
    bool IsFill() const { return mFill; }
    void CycleBrushSize(int delta);
    int  BrushSizeIndex() const { return mBrushSize; }

    bool IsDrawing() const { return mDrawing; }
    bool BeginStroke(int screenX, int screenY, const SDL_Rect& docRect);
    bool FillAt(int screenX, int screenY, const SDL_Rect& docRect);
    void ExtendStroke(int screenX, int screenY, const SDL_Rect& docRect);
    void EndStroke();

    bool HandleToolbarTap(int screenX, int screenY);
    bool IsToolbarDragging() const { return mPickMode != 0; }
    void DragToolbar(int screenX, int screenY);
    void EndToolbarDrag() { mPickMode = 0; }
    void DrawToolbar();
    void DrawOverlay(const SDL_Rect& docRect);
    void DrawPointerRing(int screenX, int screenY, const SDL_Rect& docRect) const;

    bool SaveCopy(std::string& savedDisplayPath);
    bool SavedCopy() const { return mSavedCopy; }

    void SetPage(int page);
    void SetPageSize(int width, int height);
    bool HasAnyStrokes() const;
    std::vector<int> AnnotatedPages() const;

    bool RenderPageRaster(int page, int width, int height, std::vector<Uint8>& out) const;

    struct ExportPoint {
        float u;
        float v;
    };

    struct ExportSpan {
        float u0;
        float u1;
        float v0;
        float v1;
    };

    struct ExportOp {
        std::vector<ExportPoint> points;
        std::vector<ExportSpan> spans;
        SDL_Color color = {0, 0, 0, 255};
        float width = 0.0f;
        bool eraser = false;
        bool fill = false;
    };

    std::vector<ExportOp> ExportPage(int page) const;

    void SetSaveHandler(std::function<bool(std::string&)> handler) {
        mSaveHandler = std::move(handler);
    }

    static constexpr int TOOLBAR_H = 200;
    static constexpr int TOOLBAR_TOP = static_cast<int>(Gfx::SCREEN_HEIGHT) - 80 - TOOLBAR_H;

private:
    struct Point {
        float u;
        float v;
    };

    struct FillSpan {
        float u0;
        float u1;
        float v0;
        float v1;
    };

    struct Stroke {
        std::vector<Point> points;
        std::vector<FillSpan> spans;
        SDL_Color color = {0, 0, 0, 255};
        float width = 0.006f;
        bool eraser = false;
        bool fill = false;
    };

    std::vector<Stroke> mStrokes;
    Stroke mCurrent;
    bool mDrawing = false;

    float mHue = 0.0f;
    float mSaturation = 1.0f;
    float mValue = 1.0f;
    SDL_Color mColor = {0xe0, 0x3a, 0x2f, 0xff};
    bool mEraser = false;
    bool mFill = false;
    int mBrushSize = 1;

    int mDocW = 0;
    int mDocH = 0;

    SDL_Texture* mOverlay = nullptr;
    int mOverlayW = 0;
    int mOverlayH = 0;

    SDL_Texture* mPickerTexture = nullptr;
    float mPickerHue = -1.0f;

    int mPickMode = 0;

    std::unordered_map<int, std::vector<Stroke>> mPageStrokes;
    std::unordered_map<int, std::pair<int, int>> mPageSizes;
    int mPageKey = 0;
    std::function<bool(std::string&)> mSaveHandler;

    std::string mSourcePath;
    bool mSavedCopy = false;
    std::string mStatus;
    Uint32 mStatusUntil = 0;

    void UpdateColorFromHsv();
    void DestroyOverlay();
    void RebuildOverlay();
    void EnsurePickerTexture();
    void RasterizeSurface(SDL_Surface* surface, int width, int height) const;
    void RasterizeStrokes(const std::vector<Stroke>& strokes, SDL_Surface* surface,
                          int width, int height) const;
    static void RasterizeSegment(SDL_Surface* surface, float x0, float y0, float x1, float y1,
                                 float width, SDL_Color color, bool eraser);
    void SetStatus(const std::string& text);
};

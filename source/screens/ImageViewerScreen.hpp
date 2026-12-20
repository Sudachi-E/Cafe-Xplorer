#pragma once

#include "../Screen.hpp"
#include "../utils/ui/AnnotationLayer.hpp"
#include <SDL.h>
#include <string>
#include <vector>

class ImageViewerScreen : public Screen {
public:
    explicit ImageViewerScreen(const std::string& imagePath,
                               const std::vector<std::string>& siblingPaths = {});
    ~ImageViewerScreen() override;
    void Draw() override;
    bool Update(Input &input) override;
    bool ShouldClose() const { return mShouldClose; }
    bool SavedCopy() const { return mAnnotations.SavedCopy(); }

private:
    std::string mImagePath;
    SDL_Texture* mTexture;
    int mImageWidth;
    int mImageHeight;
    float mZoom;
    float mOffsetX;
    float mOffsetY;
    float mFitScale;

    static constexpr float ZOOM_MIN  = 1.0f;
    static constexpr float ZOOM_MAX  = 8.0f;
    static constexpr float ZOOM_STEP = 0.05f;
    static constexpr float PAN_SPEED = 8.0f;
    bool mShouldClose;
    bool mLoadError;
    bool mBarsHidden;
    std::vector<std::string> mPaths;
    size_t mPathIndex;

    AnnotationLayer mAnnotations;
    bool mAnnotateMode = false;

    bool mPointerValid = false;
    int  mPointerX = 0;
    int  mPointerY = 0;
    int      mPointerHint = -1;
    uint32_t mPointerHintButton = 0;

    void LoadImage();
    void StepImage(int direction);
    void ApplyTouch(Input &input);
    void ApplyPointer(Input &input);
    void ApplyPointerAnnotation(Input &input);
    void CalculateDisplayRect(SDL_Rect& rect);
    const char* HintLeft() const;
    const char* HintCenter() const;
    const char* HintRight() const;
};

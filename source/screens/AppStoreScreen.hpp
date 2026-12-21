#pragma once

#include "../Gfx.hpp"
#include "../Screen.hpp"
#include "../input/Input.h"
#include "../utils/store/StorePackages.hpp"

#include <map>
#include <memory>
#include <string>
#include <vector>

class AppStoreScreen : public Screen {
public:
    AppStoreScreen();
    ~AppStoreScreen() override;

    void Draw() override;
    bool Update(Input &input) override;

    bool ShouldClose() const { return mShouldClose; }
    bool InstalledSomething() const { return mInstalledSomething; }

    static void Prefetch();
    static void PollPrefetch();
    static void ScanInstalled();

    struct LoadJob;
    struct InstallJob;
    struct ScanJob;

private:
    enum class View { Grid, Detail };

    static constexpr int TOUCH_INSTALL = -2;
    static constexpr int TOUCH_LAUNCH  = -3;
    static constexpr int TOUCH_UNINSTALL = -4;

    static constexpr int COLS      = 3;
    static constexpr int ROWS      = 3;
    static constexpr int TILE_W    = 580;
    static constexpr int TILE_H    = 232;
    static constexpr int TILE_GAPX = 30;
    static constexpr int TILE_GAPY = 20;
    static constexpr int GRID_LEFT = 60;
    static constexpr int GRID_TOP  = 150;
    static constexpr int ICON_SIZE = 168;
    static constexpr int ICON_PAD  = 28;
    static constexpr int TEXT_OFF  = 214;

    static constexpr int DETAIL_LEFT_X    = 60;
    static constexpr int DETAIL_LEFT_Y    = 120;
    static constexpr int DETAIL_LEFT_W    = 1120;
    static constexpr int DETAIL_PAD       = 40;
    static constexpr int DETAIL_BANNER_H  = 240;
    static constexpr int DETAIL_LINE_H    = 38;
    static constexpr int DETAIL_TEXT_SIZE = 26;
    static constexpr int SHOT_W           = 330;
    static constexpr int SHOT_H           = 186;
    static constexpr int SHOT_GAP         = 16;
    static constexpr int SHOT_COLS        = 3;
    static constexpr int SHOT_MAX         = 20;
    static constexpr int TOUCH_DRAG       = 24;

    enum OptionRow { OPT_FILTER, OPT_SORT, OPT_ORDER, OPT_SEARCH, OPT_COUNT };
    enum FilterType { FILTER_ALL, FILTER_GAMES, FILTER_EMULATORS, FILTER_TOOLS,
                      FILTER_ADVANCED, FILTER_AROMA, FILTER_LEGACY, FILTER_MISC,
                      FILTER_MAX };
    enum SortType   { SORT_UPDATED, SORT_ALPHABETICAL, SORT_SIZE, SORT_DOWNLOADS, SORT_MAX };
    enum OrderType  { ORDER_DESCENDING, ORDER_ASCENDING, ORDER_MAX };

    void BeginLoad();
    void ApplyNewList();
    void BeginInstall();
    void PollJobs();
    void RebuildVisible();
    void RefreshInstalled();
    void EnsureVisible();
    void RefreshTileText();

    struct TileText {
        std::string title;
        std::string author;
        std::string version;
    };

    struct DetailLayout {
        int bannerX;
        int bannerY;
        int bannerW;
        int bannerH;
        int headingY;
        int contentX;
        int contentY;
        int contentW;
        int contentH;
        int textHeight;
        int shotRows;
        int contentTotal;
    };

    struct DetailButtons {
        int  x;
        int  w;
        int  installY;
        int  installH;
        bool install;
        int  launchY;
        int  launchH;
        bool launch;
        int  uninstallY;
        int  uninstallH;
        bool uninstall;
    };

    DetailLayout  GetDetailLayout(const store::Package &package) const;
    DetailButtons GetDetailButtons(const store::Package &package, bool installed,
                                   bool updateAvailable) const;
    void LaunchCurrent();
    void RequestUninstall();
    void PerformUninstall();
    static bool RemoveFolder(const std::string &realPath);
    static int   ShotCount(const store::Package &package);
    SDL_Rect     ShotRect(const DetailLayout &layout, int shot) const;
    void DrawContent(const store::Package &package, const DetailLayout &layout);
    void DrawViewer();
    void ScrollContent(int pixels);
    void ScrollGrid(int rows);
    void OpenDetail(size_t position);
    void OpenViewer(int shot);
    void ApplyTouch(Input &input);
    void ApplyPointer(Input &input);

    const char *BottomBarLeftHint() const;
    const char *BottomBarRightHint() const;

    static void DrawLeaveHint(const char *title);

    void DrawGrid();
    void DrawDetail();
    void DrawOptions();
    void DrawInstallModal();
    void DrawUninstallConfirm();
    void DrawChangelogModal();
    void OpenChangelog();
    void ScrollChangelog(int pixels);
    void DrawTile(int x, int y, const store::Package &package, bool installed, bool updatable,
                  bool selected, const TileText *text);
    void DrawStatusToast();

    void DrawIcon(int x, int y, int size, const store::Package &package);
    void DrawPicture(int x, int y, int width, int height, const std::string &key,
                     const std::string &url, bool crop);
    SDL_Texture *PictureTexture(const std::string &key);
    void RequestPicture(const std::string &key, const std::string &url, bool urgent);

    void AskPicture(const std::string &key, const std::string &url);
    void StartImageFetch();
    void TrimPictures();

    size_t CurrentPackageIndex() const;
    const store::Package *CurrentPackage() const;

    bool CurrentInstalled() const;

    bool CurrentUpdateAvailable() const;

    static std::string SizeText(long long bytes);
    static std::string CountText(long long count);
    static std::string FirstGlyph(const std::string &text);
    static bool MatchesFilter(const store::Package &package, int filter);

    static bool MatchesQuery(const store::Package &package, const std::string &query);

    static bool IsThisApp(const store::Package &package);

    void OpenSearchKeyboard();
    static bool IsInstalled(const store::Package &package);


    static bool HasUpdate(const store::Package &package);
    static int  CompareNoCase(const std::string &a, const std::string &b);
    static std::vector<std::string> WrapText(const std::string &text, int size, int maxWidth);

    static int  LoadThread(int arg, const char *argv[]);
    static int  InstallThread(int arg, const char *argv[]);
    static int  ImageThread(int arg, const char *argv[]);
    static int  ScanThread(int arg, const char *argv[]);
    static void StartInstalledScan();
    static void DownloadProgress(long long done, long long total);

    std::shared_ptr<LoadJob>    mLoad;
    std::shared_ptr<InstallJob> mInstall;

    std::vector<store::Package> mPackages;
    std::vector<size_t>         mVisible;
    std::vector<uint8_t>        mInstalled;
    std::vector<uint8_t>        mUpdate;

    std::vector<TileText>    mTileText;
    std::vector<std::string> mWrapLines;
    std::string              mWrapSource;

    std::map<std::string, SDL_Texture *> mPictures;
    std::vector<std::string>             mPictureOrder;
    std::map<std::string, uint32_t>      mPictureRetry;
    std::map<std::string, uint32_t>      mPictureAsk;
    size_t                               mPictureBytes;

    bool     mTouchTracking;
    bool     mHintTapSent;
    bool     mTouchScrolling;
    int      mTouchStartY;
    int      mTouchLastY;
    int      mTouchAccum;
    size_t   mTouchTapIndex;
    int      mTouchTapShot;
    bool     mPointerValid;
    int      mPointerX;
    int      mPointerY;
    int      mPointerArrow;

    bool mViewerOpen;
    int  mViewerShot;

    View        mView;
    bool        mOptionsOpen;
    int         mOptionRow;
    int         mFilter;
    int         mSort;
    int         mOrder;
    std::string mQuery;
    size_t      mSelected;
    size_t      mScroll;
    size_t      mDetail;
    int         mDetailScroll;
    int         mDetailScrollMax;

    int         mDetailColumn;
    int         mDetailButton;
    bool        mShouldClose;

    uint32_t    mListTime;
    uint32_t    mInstalledVersion;
    bool        mWaitingScan;
    bool        mInstalledSomething;

    std::string mLoadError;
    std::string mStatusText;
    uint32_t    mStatusUntil;

    bool        mShowChangelog;
    int         mChangelogScroll;
    int         mChangelogScrollMax;
    std::vector<std::string> mChangelogLines;

    std::string mInstallError;
    bool        mShowInstallError;
    std::string mErrorTitle;
    bool        mShowUninstallConfirm;
    int         mUninstallConfirmSel;

    uint32_t mLastTick;
    float    mHoldTimer;
    float    mRepeatAccum;

    int      mPointerHint;
    uint32_t mPointerHintButton;
};

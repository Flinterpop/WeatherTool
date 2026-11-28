// The Map tab's tiles: one worker thread that downloads, caches on disk and
// decodes map and radar tiles, and a bounded in-memory cache of decoded
// bitmaps the UI thread draws from. Only tiles the map asked for in its last
// two paints are fetched (no prefetching, as OpenStreetMap's tile policy
// requires); map tiles are kept on disk for 7 days, radar and alert tiles for
// 3 hours; radar requests stay under RainViewer's 100 a minute.
#pragma once

#include "gdiplus_inc.h"
#include "radar.h"

#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace wt {

constexpr UINT WM_APP_TILES  = WM_APP + 5;   // decoded tiles are waiting: call TakeDone
constexpr UINT WM_APP_FRAMES = WM_APP + 6;   // the radar frame list arrived: call TakeFrames
constexpr UINT WM_APP_ALERTINFO = WM_APP + 7;   // the alerts at a clicked point arrived: call TakeAlertInfo

class TileStore {
public:
    TileStore() = default;
    ~TileStore();
    TileStore(const TileStore&) = delete;
    TileStore& operator=(const TileStore&) = delete;

    bool Start(HWND notify, const std::wstring& cacheDir, std::wstring& err);
    void Stop();

    // UI thread. Call NewFrame at the start of each paint, then Get for each
    // tile the paint draws: the decoded bitmap, or nullptr after queuing it
    // (unless it is known to be missing). `key` names the tile and its cache
    // file ("osm_z_x_y", "radar_t_z_x_y").
    void NewFrame();
    Gdiplus::Bitmap* Get(const std::wstring& key, const std::wstring& url, bool radar);
    Gdiplus::Bitmap* Peek(const std::wstring& key);   // cached only, never queues
    void TakeDone();                                    // on WM_APP_TILES

    // A part of a tile: the tile cut n x n, column i, row j (n = 1: all of it).
    struct Part {
        int n = 1, i = 0, j = 0;
    };
    // UI thread, during a paint: `part` of the cached tile `key` as it is
    // drawn, w x h pixels (the whole tile n w x n h) with `matrix` applied
    // (null: none), made once and kept so each later paint only copies it
    // pixel for pixel; `look` names the matrix, so a change of theme makes
    // the copy again. Null when the tile is not here or w or h is over
    // kMaxReadySide: draw the tile itself then. Copies go least recently
    // drawn first past kMaxReadyBytes, never one drawn in this paint or the
    // last. A paint spends at most kReadyBudgetMs making copies: past it Ready
    // returns null and ReadyDeferred says so, so the map is painted again to
    // make the rest.
    Gdiplus::Bitmap* Ready(const std::wstring& key, Part part, int w, int h, int look, const Gdiplus::ColorMatrix* matrix);
    Gdiplus::Bitmap* ReadyAny(const std::wstring& key, int look);   // the whole tile's copy there is, any size; never makes one
    bool ReadyDeferred() const { return deferred_; }
    static constexpr int kMaxReadySide = 2048;
    static constexpr double kReadyBudgetMs = 10.0;

    void RequestFrames(radar::Source source, bool satellite);   // the radar frame list (+ the satellite's latest)
    bool TakeFrames(radar::Frames& out, std::wstring& err);

    // The alerts in effect at a point, for a click on the map. Only the
    // latest request is answered; `seq` comes back with the result.
    void RequestAlertInfo(double lat, double lon, uint64_t seq);
    bool TakeAlertInfo(radar::AlertInfo& out, uint64_t& seq, std::wstring& err);

    size_t Queued() const;
    std::wstring LastError() const;

private:
    struct Job {
        std::wstring key, url;
        bool         radar = false;
        uint64_t     gen = 0;
    };
    struct Done {
        std::wstring key;
        std::unique_ptr<Gdiplus::Bitmap> bmp;   // null: missing
    };
    struct Cached {
        std::unique_ptr<Gdiplus::Bitmap> bmp;
        uint64_t used = 0;
    };
    struct ReadyCopy {   // a tile, or part of one, as drawn: see Ready
        std::unique_ptr<Gdiplus::Bitmap> bmp;
        std::wstring tile;                  // its cache_ key
        int      w = 0, h = 0, look = -1;
        uint64_t gen = 0;                   // the paint that last drew it
    };
    static constexpr size_t kMaxJobs   = 256;
    static constexpr size_t kMaxCached = 240;   // ~60 MB of 256 px tiles at most
    static constexpr size_t kMaxReadyBytes = 192u * 1024u * 1024u;   // tiles as drawn, besides

    void DropReady(const std::wstring& tile);   // its copies: the tile is going or replaced
    void EvictReady();
    std::unordered_map<std::wstring, ReadyCopy>::iterator EraseReady(std::unordered_map<std::wstring, ReadyCopy>::iterator it);

    void Run();
    bool Fetch(const Job& job, std::string& bytes, std::wstring& err);
    void FetchFrames(radar::Source source, bool sat);
    void FetchAlertInfo(double lat, double lon, uint64_t seq);
    bool RadarSlot();                            // worker: wait for a free radar request slot; false on Stop
    void Evict();
    void CleanOldRadar();

    HWND         notify_ = nullptr;
    std::wstring dir_;                           // cacheDir\tiles
    std::thread  worker_;

    mutable std::mutex      mu_;
    std::condition_variable cv_;
    bool                    stop_ = false;
    uint64_t                gen_ = 0;
    std::deque<Job>         jobs_;
    std::unordered_set<std::wstring> pending_;   // queued or in flight
    std::unordered_set<std::wstring> missing_;   // 404s and failures this session
    std::deque<Done>        done_;
    bool                    posted_ = false;
    bool                    framesWanted_ = false;
    radar::Source           framesSource_ = radar::Source::World;
    bool                    framesSat_ = false;
    bool                    framesReady_ = false;
    radar::Frames           frames_;
    std::wstring            framesErr_;
    bool                    infoWanted_ = false;
    double                  infoLat_ = 0.0;
    double                  infoLon_ = 0.0;
    uint64_t                infoSeq_ = 0;    // of the request wanted, then of the result ready
    bool                    infoReady_ = false;
    radar::AlertInfo        info_;
    std::wstring            infoErr_;
    std::wstring            lastErr_;
    std::deque<ULONGLONG>   radarTimes_;         // worker only

    std::unordered_map<std::wstring, Cached> cache_;   // UI thread only
    std::unordered_map<std::wstring, ReadyCopy> ready_;   // UI thread only: by tile key, plus "|n,i,j" for a part
    uint64_t useClock_ = 0;
    size_t   readyBytes_ = 0;   // of all the copies in ready_
    double   readyMs_ = 0.0;    // spent making them in this paint
    bool     deferred_ = false; // and some were left for the next
};

} // namespace wt

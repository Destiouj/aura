/* Embedded QuickTime 6 movie player for Aura on Mac OS 9. See qt_mac.h. */
#include "qt_mac.h"

#include "mac.h"
#include "media/mp4ref.h"
#include "net/net.h"

#include <stdio.h>
#include <string.h>

/* ---- QuickTimeLib dynamic bindings (Apple Movies.h / PowerPC CFM) ---- */

typedef void *AuQtMovie;
typedef void *AuQtMC;
typedef SInt32 AuQtCompResult;

enum {
    kAuQtNewMovieActive = 1 << 0,
    kAuQtNewMovieAsyncOK = 1 << 8,
    kAuQtMovieInDataForkResID = -1,
    kAuQtLoadStatePlayable = 10000L,
    kAuQtMcTopLeftMovie = 1 << 0,
    kAuQtMcScaleMovieToFit = 1 << 1,
    kAuQtMcActionPlay = 8
};

typedef pascal OSErr (*QtEnterMoviesProc)(void);
typedef pascal void (*QtExitMoviesProc)(void);
typedef pascal OSErr (*QtOpenMovieFileProc)(const FSSpec *fileSpec, short *resRefNum, SInt8 permission);
typedef pascal OSErr (*QtCloseMovieFileProc)(short resRefNum);
typedef pascal OSErr (*QtNewMovieFromFileProc)(AuQtMovie *theMovie, short resRefNum, short *resId, StringPtr resName,
                                               short newMovieFlags, Boolean *dataRefWasChanged);
typedef pascal OSErr (*QtNewMovieFromHandleProc)(AuQtMovie *theMovie, Handle h, short newMovieFlags,
                                                 Boolean *dataRefWasChanged);
typedef pascal long (*QtGetMovieLoadStateProc)(AuQtMovie theMovie);
typedef pascal void (*QtDisposeMovieProc)(AuQtMovie theMovie);
typedef pascal void (*QtSetMovieGWorldProc)(AuQtMovie theMovie, CGrafPtr port, GDHandle gdh);
typedef pascal void (*QtStopMovieProc)(AuQtMovie theMovie);
typedef pascal void (*QtMoviesTaskProc)(AuQtMovie theMovie, long maxMilliSecsToUse);
typedef pascal AuQtMC (*QtNewMovieControllerProc)(AuQtMovie theMovie, const Rect *movieRect, long someFlags);
typedef pascal void (*QtDisposeMovieControllerProc)(AuQtMC mc);
typedef pascal AuQtCompResult (*QtMCIsPlayerEventProc)(AuQtMC mc, const EventRecord *e);
typedef pascal AuQtCompResult (*QtMCIdleProc)(AuQtMC mc);
typedef pascal AuQtCompResult (*QtMCDrawProc)(AuQtMC mc, WindowPtr w);
typedef pascal AuQtCompResult (*QtMCActivateProc)(AuQtMC mc, WindowPtr w, Boolean activate);
typedef pascal AuQtCompResult (*QtMCSetControllerBoundsRectProc)(AuQtMC mc, const Rect *bounds);
typedef pascal AuQtCompResult (*QtMCSetVisibleProc)(AuQtMC mc, Boolean visible);
typedef pascal AuQtCompResult (*QtMCSetClipProc)(AuQtMC mc, RgnHandle theClip, RgnHandle movieClip);
typedef pascal AuQtCompResult (*QtMCDoActionProc)(AuQtMC mc, short action, void *params);

static struct {
    bool tried;
    bool ok;
    long version;
    int active_players;
    uint32_t seq;
    QtEnterMoviesProc EnterMovies;
    QtExitMoviesProc ExitMovies;
    QtOpenMovieFileProc OpenMovieFile;
    QtCloseMovieFileProc CloseMovieFile;
    QtNewMovieFromFileProc NewMovieFromFile;
    QtNewMovieFromHandleProc NewMovieFromHandle;
    QtGetMovieLoadStateProc GetMovieLoadState;
    QtDisposeMovieProc DisposeMovie;
    QtSetMovieGWorldProc SetMovieGWorld;
    QtStopMovieProc StopMovie;
    QtMoviesTaskProc MoviesTask;
    QtNewMovieControllerProc NewMovieController;
    QtDisposeMovieControllerProc DisposeMovieController;
    QtMCIsPlayerEventProc MCIsPlayerEvent;
    QtMCIdleProc MCIdle;
    QtMCDrawProc MCDraw;
    QtMCActivateProc MCActivate;
    QtMCSetControllerBoundsRectProc MCSetControllerBoundsRect;
    QtMCSetVisibleProc MCSetVisible;
    QtMCSetClipProc MCSetClip;
    QtMCDoActionProc MCDoAction;
} QT;

static Ptr find_sym(ConnectionID conn, const unsigned char *name)
{
    Ptr sym = NULL;
    SymClass cls;
    if (FindSymbol(conn, (ConstStr255Param)name, &sym, &cls) != noErr)
        return NULL;
    return sym;
}

void mac_qt_init(void)
{
    if (QT.tried)
        return;
    QT.tried = true;

    long ver = 0;
    if (Gestalt('qtim', &ver) != noErr || ver == 0)
        return;
    QT.version = ver;

    ConnectionID conn;
    Ptr main_addr = NULL;
    Str255 err;
    if (GetSharedLibrary((ConstStr63Param) "\pQuickTimeLib", kPowerPCArch, kReferenceCFrag, &conn, &main_addr, err) !=
        noErr)
        return;

    QT.EnterMovies = (QtEnterMoviesProc)find_sym(conn, (const unsigned char *)"\pEnterMovies");
    QT.ExitMovies = (QtExitMoviesProc)find_sym(conn, (const unsigned char *)"\pExitMovies");
    QT.OpenMovieFile = (QtOpenMovieFileProc)find_sym(conn, (const unsigned char *)"\pOpenMovieFile");
    QT.CloseMovieFile = (QtCloseMovieFileProc)find_sym(conn, (const unsigned char *)"\pCloseMovieFile");
    QT.NewMovieFromFile = (QtNewMovieFromFileProc)find_sym(conn, (const unsigned char *)"\pNewMovieFromFile");
    QT.NewMovieFromHandle = (QtNewMovieFromHandleProc)find_sym(conn, (const unsigned char *)"\pNewMovieFromHandle");
    QT.GetMovieLoadState = (QtGetMovieLoadStateProc)find_sym(conn, (const unsigned char *)"\pGetMovieLoadState");
    QT.DisposeMovie = (QtDisposeMovieProc)find_sym(conn, (const unsigned char *)"\pDisposeMovie");
    QT.SetMovieGWorld = (QtSetMovieGWorldProc)find_sym(conn, (const unsigned char *)"\pSetMovieGWorld");
    QT.StopMovie = (QtStopMovieProc)find_sym(conn, (const unsigned char *)"\pStopMovie");
    QT.MoviesTask = (QtMoviesTaskProc)find_sym(conn, (const unsigned char *)"\pMoviesTask");
    QT.NewMovieController = (QtNewMovieControllerProc)find_sym(conn, (const unsigned char *)"\pNewMovieController");
    QT.DisposeMovieController =
        (QtDisposeMovieControllerProc)find_sym(conn, (const unsigned char *)"\pDisposeMovieController");
    QT.MCIsPlayerEvent = (QtMCIsPlayerEventProc)find_sym(conn, (const unsigned char *)"\pMCIsPlayerEvent");
    QT.MCIdle = (QtMCIdleProc)find_sym(conn, (const unsigned char *)"\pMCIdle");
    QT.MCDraw = (QtMCDrawProc)find_sym(conn, (const unsigned char *)"\pMCDraw");
    QT.MCActivate = (QtMCActivateProc)find_sym(conn, (const unsigned char *)"\pMCActivate");
    QT.MCSetControllerBoundsRect =
        (QtMCSetControllerBoundsRectProc)find_sym(conn, (const unsigned char *)"\pMCSetControllerBoundsRect");
    QT.MCSetVisible = (QtMCSetVisibleProc)find_sym(conn, (const unsigned char *)"\pMCSetVisible");
    QT.MCSetClip = (QtMCSetClipProc)find_sym(conn, (const unsigned char *)"\pMCSetClip");
    QT.MCDoAction = (QtMCDoActionProc)find_sym(conn, (const unsigned char *)"\pMCDoAction");

    if (!QT.EnterMovies || !QT.ExitMovies || !QT.OpenMovieFile || !QT.CloseMovieFile || !QT.NewMovieFromFile ||
        !QT.DisposeMovie || !QT.SetMovieGWorld || !QT.NewMovieController || !QT.DisposeMovieController ||
        !QT.MCIsPlayerEvent || !QT.MCIdle || !QT.MCDraw || !QT.MCSetControllerBoundsRect || !QT.MCSetVisible)
        return;

    if (QT.EnterMovies() != noErr)
        return;

    QT.ok = true;
}

void mac_qt_quit(void)
{
    if (QT.ok && QT.ExitMovies) {
        QT.ExitMovies();
        QT.ok = false;
    }
}

bool mac_qt_available(void)
{
    return QT.ok;
}

bool mac_qt_any_active(void)
{
    return QT.active_players > 0;
}

/* ---- Per-window player ---- */

typedef enum { QT_IDLE = 0, QT_FETCHING, QT_PLAYING, QT_ERROR } QtState;

struct MacQtPlayer {
    WindowPtr win;
    QtState state;
    bool counted; /* included in QT.active_players */

    /* Placement */
    AuIRect doc_rect;
    AuIRect page_rect;
    int scroll_x, scroll_y;
    AuIRect win_rect;
    AuIRect clip_rect;
    AuIRect applied_win;
    AuIRect applied_clip;
    bool mc_visible;

    /* HTTP moov fetch */
    char *url;
    char *final_url;
    AuHttpTransfer *xfer;
    bool expect_range;
    int range_jumps;
    AuMp4MoovScan scan;

    /* Deferred transitions fired from mac_qt_idle (never re-entering au_net_pump) */
    bool pending_range;
    uint64_t pending_range_off;
    bool pending_open;
    bool pending_fail;

    /* QuickTime state */
    AuQtMovie movie;
    AuQtMC mc;
    bool auto_started;
    bool has_tmp_file;
    FSSpec tmp_spec;

    char status_msg[128];
};

static Rect to_qd_rect(AuIRect r)
{
    Rect q;
    SetRect(&q, (short)r.x0, (short)r.y0, (short)r.x1, (short)r.y1);
    return q;
}

static bool rect_eq(AuIRect a, AuIRect b)
{
    return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
}

static bool is_http_url(const char *u)
{
    return u && strlen(u) >= 7 && au_ieq(u, 7, "http://", 7);
}

static void set_counted(MacQtPlayer *q, bool on)
{
    if (q->counted == on)
        return;
    q->counted = on;
    QT.active_players += on ? 1 : -1;
}

static void inval_clip(MacQtPlayer *q)
{
    if (!q->win || au_irect_empty(q->clip_rect))
        return;
    GrafPtr saved;
    GetPort(&saved);
    SetPort((GrafPtr)q->win);
    Rect r = to_qd_rect(q->clip_rect);
    InvalRect(&r);
    SetPort(saved);
}

static void compute_rects(MacQtPlayer *q)
{
    q->win_rect.x0 = q->page_rect.x0 + q->doc_rect.x0 - q->scroll_x;
    q->win_rect.y0 = q->page_rect.y0 + q->doc_rect.y0 - q->scroll_y;
    q->win_rect.x1 = q->page_rect.x0 + q->doc_rect.x1 - q->scroll_x;
    q->win_rect.y1 = q->page_rect.y0 + q->doc_rect.y1 - q->scroll_y;
    q->clip_rect = au_irect_intersect(q->win_rect, q->page_rect);
}

static void apply_mc_geometry(MacQtPlayer *q, bool force)
{
    if (!q->mc)
        return;
    GrafPtr saved;
    GetPort(&saved);
    SetPort((GrafPtr)q->win);

    bool vis = !au_irect_empty(q->clip_rect);
    if (!vis) {
        if (q->mc_visible || force) {
            QT.MCSetVisible(q->mc, false);
            q->mc_visible = false;
        }
        SetPort(saved);
        return;
    }

    if (force || !rect_eq(q->win_rect, q->applied_win)) {
        Rect wr = to_qd_rect(q->win_rect);
        QT.MCSetControllerBoundsRect(q->mc, &wr);
        q->applied_win = q->win_rect;
    }
    if (QT.MCSetClip && (force || !rect_eq(q->clip_rect, q->applied_clip))) {
        RgnHandle rgn = NewRgn();
        if (rgn) {
            Rect cr = to_qd_rect(q->clip_rect);
            RectRgn(rgn, &cr);
            QT.MCSetClip(q->mc, rgn, rgn);
            DisposeRgn(rgn);
        }
        q->applied_clip = q->clip_rect;
    }
    if (!q->mc_visible || force) {
        QT.MCSetVisible(q->mc, true);
        q->mc_visible = true;
    }
    SetPort(saved);
}

static void set_error(MacQtPlayer *q, const char *msg)
{
    if (q->xfer) {
        au_http_cancel(q->xfer);
        q->xfer = NULL;
    }
    q->pending_range = false;
    q->pending_open = false;
    q->pending_fail = false;
    q->state = QT_ERROR;
    set_counted(q, false);
    snprintf(q->status_msg, sizeof q->status_msg, "%s", msg ? msg : "Video playback failed");
    inval_clip(q);
}

static void set_status(MacQtPlayer *q, const char *msg)
{
    snprintf(q->status_msg, sizeof q->status_msg, "%s", msg ? msg : "");
    inval_clip(q);
}

/* ---- HTTP moov fetcher callbacks ---- */

static void start_http_fetch(MacQtPlayer *q, const char *url, int64_t range_start);

static void cb_response(void *ctx, AuHttpTransfer *t, const AuHttpResponse *r)
{
    MacQtPlayer *q = ctx;
    if (t != q->xfer)
        return;

    if (r->url && r->url[0]) {
        au_free(q->final_url);
        q->final_url = au_strndup(r->url, strlen(r->url));
    }

    if (q->final_url && !is_http_url(q->final_url)) {
        snprintf(q->status_msg, sizeof q->status_msg, "Video redirected to HTTPS (HTTP only)");
        q->pending_fail = true;
        au_http_cancel(t);
        q->xfer = NULL;
        return;
    }

    if (q->expect_range) {
        if (r->status == 416 && q->scan.dash_mode && q->scan.sample_count > 0) {
            au_http_cancel(t);
            q->xfer = NULL;
            if (au_mp4_scan_eof(&q->scan) == AU_MP4_HAVE_MOOV) {
                q->pending_open = true;
                return;
            }
            snprintf(q->status_msg, sizeof q->status_msg, "%s",
                     q->scan.error[0] ? q->scan.error : "Malformed DASH stream");
            q->pending_fail = true;
            return;
        }
        if (r->status != 206) {
            snprintf(q->status_msg, sizeof q->status_msg, "Server does not support HTTP Range (HTTP %d)", r->status);
            q->pending_fail = true;
            au_http_cancel(t);
            q->xfer = NULL;
            return;
        }
    } else {
        if (r->status < 200 || r->status >= 300) {
            snprintf(q->status_msg, sizeof q->status_msg, "Video request failed (HTTP %d)", r->status);
            q->pending_fail = true;
            au_http_cancel(t);
            q->xfer = NULL;
            return;
        }
        if (r->content_length > 0)
            q->scan.total_size = (uint64_t)r->content_length;
    }
}

static void cb_data(void *ctx, AuHttpTransfer *t, const void *data, size_t len)
{
    MacQtPlayer *q = ctx;
    if (t != q->xfer || q->pending_range || q->pending_open || q->pending_fail)
        return;

    AuMp4ScanStatus st = au_mp4_scan_feed(&q->scan, (const uint8_t *)data, len);
    if (st == AU_MP4_MORE)
        return;

    au_http_cancel(t);
    q->xfer = NULL;

    if (st == AU_MP4_NEED_RANGE) {
        int max_jumps = q->scan.dash_mode ? 512 : 4;
        if (q->range_jumps >= max_jumps) {
            snprintf(q->status_msg, sizeof q->status_msg, "Too many Range jumps searching for movie index");
            q->pending_fail = true;
            return;
        }
        q->range_jumps++;
        q->pending_range = true;
        q->pending_range_off = q->scan.next_offset;
    } else if (st == AU_MP4_HAVE_MOOV) {
        q->pending_open = true;
    } else {
        snprintf(q->status_msg, sizeof q->status_msg, "%s",
                 q->scan.error[0] ? q->scan.error : "Malformed MP4 stream");
        q->pending_fail = true;
    }
}

static void cb_done(void *ctx, AuHttpTransfer *t, AuNetError err)
{
    MacQtPlayer *q = ctx;
    if (t != q->xfer)
        return;
    q->xfer = NULL;

    if (q->pending_range || q->pending_open || q->pending_fail)
        return;

    if (err == AU_NET_OK) {
        AuMp4ScanStatus st = au_mp4_scan_eof(&q->scan);
        if (st == AU_MP4_HAVE_MOOV) {
            q->pending_open = true;
            return;
        }
        snprintf(q->status_msg, sizeof q->status_msg, "%s",
                 q->scan.error[0] ? q->scan.error : "Movie index not found");
        q->pending_fail = true;
        return;
    }

    snprintf(q->status_msg, sizeof q->status_msg, "Network error: %s", au_net_error_name(err));
    q->pending_fail = true;
}

static void start_http_fetch(MacQtPlayer *q, const char *url, int64_t range_start)
{
    AuNet *net = g_app ? au_app_net(g_app) : NULL;
    if (!net) {
        set_error(q, "Network stack is not available");
        return;
    }
    AuHttpRequest rq;
    au_http_request_init(&rq, url);
    rq.dest = AU_DEST_EMPTY;
    rq.mode = AU_MODE_NO_CORS;
    rq.no_cache = true;
    rq.allow_http_fallback = true;
    rq.range_start = range_start;
    rq.range_end = -1;
    q->expect_range = (range_start >= 0);

    AuHttpCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.ctx = q;
    cb.response = cb_response;
    cb.data = cb_data;
    cb.done = cb_done;

    q->xfer = au_http_start(net, &rq, &cb);
    au_http_request_free(&rq);
    if (!q->xfer)
        set_error(q, "Could not start HTTP video request");
}

/* ---- Write reference .mov and embed MovieController ---- */

static bool write_temp_mov(MacQtPlayer *q, const uint8_t *bytes, size_t len, OSErr *out_err)
{
    short vref = 0;
    long dir = 0;
    OSErr err = FindFolder(-32768, 'temp', true, &vref, &dir);
    if (err != noErr)
        err = FindFolder(-32768, kDesktopFolderType, true, &vref, &dir);
    if (err != noErr) {
        *out_err = err;
        return false;
    }

    char cname[32];
    QT.seq++;
    snprintf(cname, sizeof cname, "MillaVid%lu.mov", (unsigned long)QT.seq);
    Str255 pname;
    mac_pstr(cname, pname);

    FSSpec spec;
    err = FSMakeFSSpec(vref, dir, pname, &spec);
    if (err == noErr)
        FSpDelete(&spec);
    else if (err != fnfErr) {
        *out_err = err;
        return false;
    }

    err = FSpCreate(&spec, 'TVOD', 'MooV', smSystemScript);
    if (err != noErr) {
        *out_err = err;
        return false;
    }
    short ref = 0;
    err = FSpOpenDF(&spec, fsRdWrPerm, &ref);
    if (err != noErr) {
        FSpDelete(&spec);
        *out_err = err;
        return false;
    }
    long count = (long)len;
    err = FSWrite(ref, &count, bytes);
    OSErr cerr = FSClose(ref);
    FlushVol(NULL, vref);
    if (err == noErr)
        err = cerr;
    if (err != noErr || (size_t)count != len) {
        FSpDelete(&spec);
        *out_err = err != noErr ? err : ioErr;
        return false;
    }

    q->tmp_spec = spec;
    q->has_tmp_file = true;
    return true;
}

static void open_movie_from_moov(MacQtPlayer *q)
{
    const char *stream_url = (q->final_url && q->final_url[0]) ? q->final_url : q->url;
    if (!is_http_url(stream_url)) {
        set_error(q, "QuickTime streaming requires an http:// URL");
        return;
    }

    size_t ref_len = 0;
    AuMp4RefInfo info;
    uint8_t *ref = au_mp4_build_ref_mov((const uint8_t *)q->scan.moov.data, q->scan.moov.len, stream_url, &ref_len,
                                        &info);
    au_mp4_scan_free(&q->scan);
    if (!ref || ref_len == 0) {
        au_free(ref);
        set_error(q, "Could not build QuickTime reference movie");
        return;
    }
    if (info.dref_count == 0) {
        au_free(ref);
        set_error(q, "MP4 has no data reference ('dref') for streaming");
        return;
    }

    short flags = (short)(kAuQtNewMovieActive | kAuQtNewMovieAsyncOK);
    Boolean changed = false;
    AuQtMovie movie = NULL;
    OSErr err_h = -1;
    OSErr err_f = -1;

    /* 1. Try NewMovieFromHandle first: feeds the rewritten 'moov' directly
     *    in memory with newMovieAsyncOK so URL data refs load asynchronously. */
    if (QT.NewMovieFromHandle) {
        OSErr herr = noErr;
        Handle h = TempNewHandle((Size)ref_len, &herr);
        if (!h || herr != noErr)
            h = NewHandle((Size)ref_len);
        if (h) {
            HLock(h);
            memcpy(*h, ref, ref_len);
            HUnlock(h);
            err_h = QT.NewMovieFromHandle(&movie, h, flags, &changed);
            DisposeHandle(h);
            if (err_h != noErr)
                movie = NULL;
        }
    }

    /* 2. Fall back to writing a temp .mov and opening via OpenMovieFile +
     *    NewMovieFromFile with movieInDataForkResID (-1) and newMovieAsyncOK. */
    if (!movie) {
        OSErr werr = noErr;
        if (write_temp_mov(q, ref, ref_len, &werr)) {
            short mref = 0;
            err_f = QT.OpenMovieFile(&q->tmp_spec, &mref, fsRdPerm);
            if (err_f == noErr) {
                short res_id = kAuQtMovieInDataForkResID;
                changed = false;
                err_f = QT.NewMovieFromFile(&movie, mref, &res_id, NULL, flags, &changed);
                QT.CloseMovieFile(mref);
                if (err_f != noErr)
                    movie = NULL;
            }
        } else {
            err_f = werr;
        }
    }
    au_free(ref);

    if (!movie) {
        char msg[128];
        snprintf(msg, sizeof msg, "QT open failed H=%d F=%d (qt=%08lx %luB d=%d)", (int)err_h, (int)err_f,
                 (unsigned long)QT.version, (unsigned long)ref_len, info.dref_count);
        set_error(q, msg);
        return;
    }

    GrafPtr saved;
    GetPort(&saved);
    SetPort((GrafPtr)q->win);

    QT.SetMovieGWorld(movie, (CGrafPtr)q->win, NULL);
    compute_rects(q);
    Rect bounds = to_qd_rect(q->win_rect);
    AuQtMC mc = QT.NewMovieController(movie, &bounds, kAuQtMcTopLeftMovie | kAuQtMcScaleMovieToFit);
    if (!mc) {
        QT.DisposeMovie(movie);
        SetPort(saved);
        set_error(q, "QuickTime could not create MovieController");
        return;
    }

    q->movie = movie;
    q->mc = mc;
    q->auto_started = false;
    q->state = QT_PLAYING;
    q->status_msg[0] = 0;
    set_counted(q, true);

    apply_mc_geometry(q, true);
    if (QT.MCDoAction && (!QT.GetMovieLoadState || QT.GetMovieLoadState(q->movie) >= kAuQtLoadStatePlayable)) {
        QT.MCDoAction(q->mc, kAuQtMcActionPlay, (void *)0x00010000L);
        q->auto_started = true;
    }
    if (q->mc_visible)
        QT.MCDraw(q->mc, q->win);
    SetPort(saved);
}

/* ---- Public API ---- */

MacQtPlayer *mac_qt_new(WindowPtr win)
{
    MacQtPlayer *q = au_calloc(sizeof *q);
    q->win = win;
    return q;
}

void mac_qt_stop(MacQtPlayer *q)
{
    if (!q)
        return;
    AuIRect old_clip = q->clip_rect;
    if (q->xfer) {
        au_http_cancel(q->xfer);
        q->xfer = NULL;
    }
    au_mp4_scan_free(&q->scan);
    au_free(q->url);
    q->url = NULL;
    au_free(q->final_url);
    q->final_url = NULL;

    if (q->mc || q->movie) {
        GrafPtr saved;
        GetPort(&saved);
        SetPort((GrafPtr)q->win);
        if (q->movie && QT.StopMovie)
            QT.StopMovie(q->movie);
        if (q->mc) {
            QT.DisposeMovieController(q->mc);
            q->mc = NULL;
        }
        if (q->movie) {
            QT.DisposeMovie(q->movie);
            q->movie = NULL;
        }
        SetPort(saved);
    }
    if (q->has_tmp_file) {
        FSpDelete(&q->tmp_spec);
        q->has_tmp_file = false;
    }

    q->state = QT_IDLE;
    q->pending_range = false;
    q->pending_open = false;
    q->pending_fail = false;
    q->mc_visible = false;
    q->clip_rect = (AuIRect){0, 0, 0, 0};
    q->win_rect = (AuIRect){0, 0, 0, 0};
    q->applied_win = (AuIRect){0, 0, 0, 0};
    q->applied_clip = (AuIRect){0, 0, 0, 0};
    q->status_msg[0] = 0;
    set_counted(q, false);

    if (q->win && !au_irect_empty(old_clip)) {
        GrafPtr saved;
        GetPort(&saved);
        SetPort((GrafPtr)q->win);
        Rect r = to_qd_rect(old_clip);
        InvalRect(&r);
        SetPort(saved);
    }
}

void mac_qt_free(MacQtPlayer *q)
{
    if (!q)
        return;
    mac_qt_stop(q);
    au_free(q);
}

bool mac_qt_play(MacQtPlayer *q, const char *url, AuIRect doc_rect, AuIRect page_rect, int scroll_x, int scroll_y)
{
    if (!q || !url || !url[0])
        return false;
    mac_qt_stop(q);

    q->doc_rect = doc_rect;
    q->page_rect = page_rect;
    q->scroll_x = scroll_x;
    q->scroll_y = scroll_y;
    compute_rects(q);

    if (!QT.ok) {
        set_error(q, "QuickTime is not installed on this Mac");
        return false;
    }
    if (!is_http_url(url)) {
        set_error(q, "QuickTime streaming currently supports http:// URLs");
        return false;
    }

    q->url = au_strndup(url, strlen(url));
    q->final_url = au_strndup(url, strlen(url));
    q->range_jumps = 0;
    q->state = QT_FETCHING;
    set_counted(q, true);
    au_mp4_scan_init(&q->scan, 0);
    set_status(q, "Loading video index...");
    start_http_fetch(q, q->url, -1);
    return true;
}

void mac_qt_layout(MacQtPlayer *q, AuIRect page_rect, int scroll_x, int scroll_y)
{
    if (!q || q->state == QT_IDLE)
        return;
    q->page_rect = page_rect;
    q->scroll_x = scroll_x;
    q->scroll_y = scroll_y;
    compute_rects(q);
    if (q->state == QT_PLAYING)
        apply_mc_geometry(q, false);
}

AuIRect mac_qt_visible_rect(const MacQtPlayer *q)
{
    if (!q || q->state == QT_IDLE)
        return (AuIRect){0, 0, 0, 0};
    return q->clip_rect;
}

bool mac_qt_is_active(const MacQtPlayer *q)
{
    return q && q->state != QT_IDLE;
}

void mac_qt_idle(MacQtPlayer *q)
{
    if (!q || q->state == QT_IDLE)
        return;

    if (q->pending_fail) {
        char msg[128];
        snprintf(msg, sizeof msg, "%s", q->status_msg);
        set_error(q, msg);
        return;
    }
    if (q->pending_range) {
        uint64_t off = q->pending_range_off;
        q->pending_range = false;
        au_mp4_scan_seek(&q->scan, off);
        if (q->scan.dash_mode) {
            char msg[64];
            snprintf(msg, sizeof msg, "Indexing DASH stream (%d)...", q->range_jumps);
            set_status(q, msg);
        } else {
            set_status(q, "Seeking movie index...");
        }
        start_http_fetch(q, q->final_url ? q->final_url : q->url, (int64_t)off);
        return;
    }
    if (q->pending_open) {
        q->pending_open = false;
        set_status(q, "Opening in QuickTime...");
        open_movie_from_moov(q);
        return;
    }

    if (q->state == QT_PLAYING && q->mc) {
        GrafPtr saved;
        GetPort(&saved);
        SetPort((GrafPtr)q->win);
        QT.MCIdle(q->mc);
        if (q->movie && QT.MoviesTask)
            QT.MoviesTask(q->movie, 0);
        if (!q->auto_started && q->movie && QT.GetMovieLoadState && QT.MCDoAction &&
            QT.GetMovieLoadState(q->movie) >= kAuQtLoadStatePlayable) {
            QT.MCDoAction(q->mc, kAuQtMcActionPlay, (void *)0x00010000L);
            q->auto_started = true;
        }
        SetPort(saved);
    }
}

void mac_qt_draw(MacQtPlayer *q)
{
    if (!q || q->state == QT_IDLE || au_irect_empty(q->clip_rect))
        return;

    GrafPtr saved;
    GetPort(&saved);
    SetPort((GrafPtr)q->win);

    if (q->state == QT_PLAYING && q->mc && q->mc_visible) {
        Rect cr = to_qd_rect(q->clip_rect);
        ClipRect(&cr);
        QT.MCDraw(q->mc, q->win);
        Rect all;
        GetWindowPortBounds(q->win, &all);
        ClipRect(&all);
        SetPort(saved);
        return;
    }

    /* Loading or error status box drawn directly inside the video rect. */
    Rect cr = to_qd_rect(q->clip_rect);
    ClipRect(&cr);
    RGBColor bg = {0x1818, 0x1818, 0x1818};
    RGBColor fg = {0xF0F0, 0xF0F0, 0xF0F0};
    RGBColor br = {0x5050, 0x5050, 0x5050};
    RGBBackColor(&bg);
    EraseRect(&cr);
    RGBForeColor(&br);
    FrameRect(&cr);
    RGBForeColor(&fg);
    TextFont(3); /* Geneva */
    TextSize(10);
    TextFace(0);
    Str255 ps;
    mac_pstr(q->status_msg[0] ? q->status_msg : "QuickTime", ps);
    short tw = StringWidth(ps);
    short cx = (short)((cr.left + cr.right - tw) / 2);
    short cy = (short)((cr.top + cr.bottom) / 2 + 4);
    if (cx < cr.left + 8)
        cx = (short)(cr.left + 8);
    MoveTo(cx, cy);
    DrawString(ps);
    ForeColor(blackColor);
    BackColor(whiteColor);
    Rect all;
    GetWindowPortBounds(q->win, &all);
    ClipRect(&all);
    SetPort(saved);
}

void mac_qt_activate(MacQtPlayer *q, bool on)
{
    if (!q || q->state != QT_PLAYING || !q->mc || !QT.MCActivate)
        return;
    GrafPtr saved;
    GetPort(&saved);
    SetPort((GrafPtr)q->win);
    QT.MCActivate(q->mc, q->win, on ? true : false);
    SetPort(saved);
}

bool mac_qt_event(MacQtPlayer *q, const EventRecord *ev)
{
    if (!q || q->state != QT_PLAYING || !q->mc || !q->mc_visible || !ev)
        return false;

    GrafPtr saved;
    GetPort(&saved);
    SetPort((GrafPtr)q->win);

    if (ev->what == mouseDown) {
        Point pt = ev->where;
        GlobalToLocal(&pt);
        Rect cr = to_qd_rect(q->clip_rect);
        if (!PtInRect(pt, &cr)) {
            SetPort(saved);
            return false;
        }
        (void)QT.MCIsPlayerEvent(q->mc, ev);
        SetPort(saved);
        return true; /* absorb clicks inside the player box */
    }

    if (ev->what == keyDown || ev->what == autoKey) {
        unsigned char ch = (unsigned char)(ev->message & charCodeMask);
        if (ch == ' ' || ch == 0x1C || ch == 0x1D || ch == 0x1E || ch == 0x1F) {
            bool used = QT.MCIsPlayerEvent(q->mc, ev) != 0;
            SetPort(saved);
            return used;
        }
    }

    SetPort(saved);
    return false;
}

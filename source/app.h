// JellyFin [PS] for PS4 - Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// GPL-3.0-or-later, with the attribution terms in NOTICE.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <time.h>
#include "jellyfin_api.h"
#include "json_lite.h"
#include "theme.h"
#include "platform.h"
#include <string>
#include <vector>
struct Person { std::string id,name,role; bool image=false; };
// A Live TV channel's current show (Home's On Now row): its name, episode,
// image (the programme's id; empty: the channel's logo) and times.
struct Item { JFItem base{}; std::string overview,cast,genres,rating,collection,director,community,series,series_id,tagline,album,album_id,artist,now_on,now_sub,now_image; time_t now_start=0,now_stop=0; std::vector<Person> people; std::string local,season_id; int year=0,season=0,episode=0; uint64_t resume=0, duration=0; bool favourite=false, played=false, backdrop=false; };
struct Page { std::vector<Item> items; int total=0; };
// saver: the Artwork screensaver; saver_delay: idle seconds before it starts.
// language: "auto" (follow the console) or a code such as "ja" (language.h).
// hd1080: ask the server for 1920x1080 instead of 1280x720 (experimental).
// method: how a film or song reaches the player (PLAY_*).
enum PlayMethod { PLAY_AUTO, PLAY_DIRECT_FILE, PLAY_TRANSCODE };
struct Settings { int bitrate=20000000; bool resume=true; int method=PLAY_AUTO; bool saver=true; int saver_delay=180; std::string language="auto"; bool hd1080=true;
 // debug_log: write the diagnostic log. pic_*: the L1 picture mode (picture_size.h).
 bool debug_log=false; int pic_aspect=0,pic_w=100,pic_h=100,pic_x=0,pic_y=0;
 // stats: the playback statistics panel over the player (R3 while playing).
 bool stats=false;
 // viz: the music visualizer (MusicViz in ui_view.h; Square cycles it).
 int viz=0;
 // volume: the player's, 0..100 in steps of 5 (the bar's Volume chip; music: Up / Down).
 int volume=100;
 // home_order: Home's My Media, as library ids joined by ','; empty is the
 // default (Live TV, Films, Shows, then the rest).
 std::string home_order;
 // skip_intro / skip_outro: what the server's intro and credits markers
 // (media segments) do -- SKIP_OFF, SKIP_BUTTON (Triangle skips) or SKIP_AUTO.
 int skip_intro=2,skip_outro=1;
 // The Live TV guide (guide.h): Auto-Update, the address the viewer typed,
 // and the one found in the playlist (remembered so non-admins have it too).
 bool guide_auto=true; std::string guide_url,guide_found;
 // home_onnow: Home's On Now row of Live TV channels.
 bool home_onnow=true;
 // download_usb: Downloads go to a USB drive (directly, or through GoldHEN's FTP server).
 bool download_usb=false;
 // Subtitles (subtitles.h): drawn by the console or burned in by the server,
 // and the console's face and look.
 // Text subtitles' size and height (SUBSIZE_*, SUBPOS_*).
 bool sub_console=true; int sub_font=0,sub_colour=0,sub_size=1,sub_pos=1; };
enum { SKIP_OFF, SKIP_BUTTON, SKIP_AUTO };
// An intro or the credits, as the server marks them, in ms from the start.
struct MediaSegment { bool outro=false; uint64_t start=0,end=0; };
// The item's chapters on the server, in order, each with its chapter image's
// path when the server has made one; empty when it has none.
std::vector<PlayerChapter> fetch_chapters(const std::string& item_id);
// Jellyfin's trickplay (10.9+): seek thumbnails width x height, laid out in
// JPEG sheets of tile_w x tile_h, one every interval_ms; count in all.
struct TrickplayInfo { std::string item,source; int width=0,height=0,tile_w=0,tile_h=0,count=0; uint64_t interval_ms=0; };
// The item's trickplay for this media source (or its first), at the width
// nearest 320; false when the server has made none.
bool fetch_trickplay(const std::string& item_id,const std::string& source_id,TrickplayInfo& out);
// The item's intro and credits markers (Jellyfin 10.10+ with a segment
// provider such as the Intro Skipper plugin); empty when it has none.
std::vector<MediaSegment> fetch_segments(const std::string& item_id);
// Whether the server can mark intros and credits: 1 yes (10.10+ with a
// segment plugin such as Intro Skipper), 0 no, -1 can't tell (the plugin list
// is for admins only). Asked once per sign-in.
int segments_supported();
extern Settings settings;
extern std::string device_id, data_dir, last_error;
bool storage_init(int user);
bool save_settings();
bool load_session();
// Share Sign-in: this user's account lent to the console's users without one.
enum { SHARE_OFF, SHARE_MINE, SHARE_OTHER, SHARE_USING };
extern bool g_session_shared;
int share_state();
bool share_set(bool on);
// The shared account's name, for a user who may use it ("" when there is
// none, or it is their own), and taking it up (the sign-in screen's choice).
std::string shared_name();
bool share_use();
bool save_session();
bool login(const std::string& user,const std::string& password);
void logout();
void app_shutdown();
std::string http_failure_detail();
// https:// servers whose certificate the PS4 cannot verify (self-signed, or a
// newer authority) but the viewer trusts, as "https://host:port" origins; and
// whether this thread's last request was refused over its certificate.
void http_trust_servers(const std::vector<std::string>& origins);
std::string http_origin(const std::string& url);
bool http_certificate_refused();
// The trusted servers, kept for every user of the console (app.cpp).
void trusted_servers_load();
bool trust_server(const std::string& url);
// Stream a GET to a file (see http_ps4.cpp); returns the HTTP status or -1.
#include <functional>
int http_download_file(const char* url,const char* path,const std::function<bool(uint64_t,uint64_t)>& progress);
// The same, carrying on from `offset` bytes already in `path` (Range); 200 when complete.
int http_download_resume(const char* url,const char* path,uint64_t offset,const std::function<bool(uint64_t,uint64_t)>& progress);
// The same into anything. begin says where the bytes start (0: over the top of
// whatever was there, as the server ignored the range); a false from begin or
// write stops the download. finish(false) is a download given up on.
struct DownloadSink { virtual ~DownloadSink(){} virtual bool begin(uint64_t base)=0; virtual bool write(const char* bytes,size_t count)=0; virtual bool finish(bool complete)=0; virtual std::string describe()const=0; };
int http_download_to(const char* url,DownloadSink& sink,uint64_t offset,const std::function<bool(uint64_t,uint64_t)>& progress);
// The same through FFmpeg's HTTPS (updater.cpp), for hosts the console's own
// HTTP library cannot reach (GitHub's release files). 200, or -1.
int ffmpeg_download_file(const char* url,const char* path,const std::function<bool(uint64_t,uint64_t)>& progress);
int http_context_id();
int http_ssl_context_id();
// Page modes beyond 0 (a folder), 1 Continue, 2 Favourites, 3 Live TV and
// 4 a filmography: a film / show / music library, and an album's tracks.
enum { MODE_MOVIES=5, MODE_SHOWS=6, MODE_MUSIC=7, MODE_ALBUM=8,
 // A music library's other tabs (PS3 sub-tabs: Albums, Artists, Playlists,
 // Genres, Songs) -- `parent` stays the library -- and what they open: an
 // artist's or genre's albums, and a playlist's tracks in its own order.
 MODE_ARTISTS=9, MODE_PLAYLISTS=10, MODE_GENRES=11, MODE_SONGS=12,
 MODE_ARTIST=13, MODE_GENRE=14, MODE_PLAYLIST=15 };
// The music tabs in L2 / R2 order, and which one a mode is (-1: not a tab).
constexpr int MUSIC_TABS=5;
int music_tab_mode(int tab);
int music_tab_of(int mode);
const char* music_tab_name(int tab);
bool fetch_page(const std::string& parent, int start, const std::string& query, int mode, Page& page, const std::string& letter="");
// Library pages are cached; neighbouring pages are fetched ahead in the background.
void prefetch_page(const std::string& parent,int start,const std::string& query,int mode,const std::string& letter="");
bool page_ready(const std::string& parent,int start,const std::string& query,int mode,const std::string& letter="");
void page_cache_clear();
void page_cache_stop();
// Classic Home rows, as on the PS3: Continue Watching, Next Up and Latest <library>.
// HOME_ONNOW: Live TV channels with what is on now (the server's guide, else
// the one downloaded to the PS4), as the web client's "On Now".
enum HomeRowKind { HOME_CONTINUE, HOME_NEXTUP, HOME_LATEST, HOME_ONNOW };
// Thread-safe: its own buffer, and last_error is left alone.
bool fetch_home_row(HomeRowKind kind,const Item& library,Page& page);
// An album's tracks in disc and track order.
bool fetch_album_tracks(const std::string& album_id,Page& page);
// Search (PS3 live search): films, shows, episodes, music, collections,
// playlists and channels matching `term`. Thread-safe, its own buffer.
bool search_library(const std::string& term,Page& page);
// The last eight terms whose results were opened, newest first; remember_search
// puts one at the front (a repeat, compared without case, moves up).
std::vector<std::string> recent_searches();
// Downloads (downloads.cpp): the episodes / tracks an item stands for, and an
// item's JSON as the server gives it. Any thread.
bool download_targets(const Item& item,std::vector<Item>& out);
std::string item_json(const std::string& id);
void remember_search(const std::string& term);
// Square on a recent search removes it.
void forget_search(const std::string& term);
// The episodes either side of `episode` in its series, across seasons.
// has_prev / has_next say which exist.
bool fetch_adjacent_episodes(const Item& episode,Item& prev,Item& next,bool& has_prev,bool& has_next);
bool fetch_detail(const Item&, Item&);
bool parse_preview_item(const char* json,Item& result);
bool playback_url(const Item&, int audio, int sub, const std::string& selected_source, std::string& url, std::string& session, std::string& source_id);
// Whether the last playback_url() is the original file (the server sends it
// as it is: positions are absolute) rather than a transcode from the resume point.
bool playback_is_static();
// How the last playback_url() reaches the player, for the statistics panel:
// "Direct play", "Direct stream", "Transcode" and the like, and the server's
// reasons for converting it ("Audio Codec Not Supported"), if any.
std::string playback_method();
std::string playback_reasons();
// Whether the last playback_url() is a Live TV channel's own stream, played
// straight from its provider rather than through the server.
bool playback_is_remote();
// The next playback_url() goes through the server even where a channel could
// be played directly (after a direct stream failed to start).
void playback_force_server_once();
// The next playback_url() asks the server for an H264/AAC transcode, whatever
// could be sent as it is (after the player could not decode the original).
void playback_force_transcode_once();
// Which audio track of the file to play after a playback_url() that sends the
// original file, as the player numbers them; 0 when the player may choose.
int playback_audio_track();
// The subtitles the player draws for the stream playback_url() gave: a track in
// the file (1 for its first subtitle track; 0 none) or a file the server sends
// beside it (""). Neither when there are none, or the server burned them in.
int playback_subtitle_track();
std::string playback_subtitle_url();
// Stopped report, transcode clean-up and live stream close, on a thread of
// their own: leaving the player does not wait for the server.
void finish_playback(const Item& item,const std::string& session,const std::string& source,uint64_t ms,bool paused);
void report_playback(const char* event, const Item&, const std::string& session,const std::string& source,uint64_t ms,bool paused);
void end_playback(const std::string& session);
std::string json_quote(const std::string&);
std::string encode(const std::string&);
void plog(const char*);
const char *jf_data_path(const char*);

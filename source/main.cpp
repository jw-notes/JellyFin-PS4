// JellyFin [PS] for PS4 - Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// GPL-3.0-or-later, with the attribution terms in NOTICE.
#include "app.h"
#include "thread_priority.h"
#include "mono_clock.h"
#include "auth.h"
#include "platform.h"
#include "art.h"
#include "facts.h"
#include "ui_view.h"
#include "input_model.h"
#include "boot_anim.h"
#include "screensaver.h"
#include "livetv_view.h"
#include "guide.h"
#include "api_userdata.h"
#include "buffering.h"
#include "music_viz.h"
#include "language.h"
#include "updater.h"
#include "downloads.h"
#include "trickplay.h"
#include "local_media.h"
#include "subtitles.h"
#include "../vendor/ps3/source/player/core/picture_size.h"
#include <orbis/_types/pad.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <list>
#include <functional>
#include <random>
#include <memory>
#include <atomic>
#include "../vendor/ps3/source/ui/render/peek.h"
#ifndef JF_BUILD_VERSION
#define JF_BUILD_VERSION "host"
#endif
static bool running=true;
static int play_generation=0;
// `title` is English: the tab is picked by it, then it is shown translated.
static void header(const std::string& title){app_header(T(title.c_str()),title=="Settings"?"Settings":"Home");}
static void notice(const std::string& s){header("");face_text(64,86,T(s.c_str()),g_theme.text,24,TextFace::Classic);present();}
static uint32_t press(){return ui_input();}
static void wait_release(){ui_input_sync();}
static uint64_t now_ms(){return mono_ms();}
static void error_screen(){UiInputScope input_scope;wait_release();for(;;){header("Request failed");wrapped(60,160,last_error,g_theme.text);hint_bar({{'C',"Return"}});present();if(press()&ORBIS_PAD_BUTTON_CIRCLE)break;usleep(16000);}}
static void about_screen(){
 UiInputScope input_scope;int section=0,top=0;wait_release();
 for(;;){draw_about(section,top);present();auto b=press();
  if(b&ORBIS_PAD_BUTTON_CIRCLE)return;
  if(b&(ORBIS_PAD_BUTTON_L1|ORBIS_PAD_BUTTON_LEFT)&&section>0){section--;top=0;}
  if(b&(ORBIS_PAD_BUTTON_R1|ORBIS_PAD_BUTTON_RIGHT)&&section<about_sections_count()-1){section++;top=0;}
  if(b&ORBIS_PAD_BUTTON_DOWN)top+=27;if(b&ORBIS_PAD_BUTTON_UP)top-=27;
  top=std::max(0,std::min(top,about_max_scroll(section)));}
}
// ---- Settings ----------------------------------------------------------------
// The PS3's two levels: categories, then a category's rows. Each row is
// English at its use (translated when drawn); its value, X and Left / Right
// are the switches below.
// Home's My Media (and its Latest rows) in order: the viewer's own (Settings ›
// Home Order), else Live TV, Films, Shows, then the rest -- Music and others --
// as the server sends them. Libraries the saved order does not name (added
// since) follow it in that default order.
static void order_libraries(std::vector<Item>& libraries){
 auto rank=[](const Item& l){return l.collection=="livetv"?0:l.collection=="movies"?1:l.collection=="tvshows"?2:3;};
 std::stable_sort(libraries.begin(),libraries.end(),[&](const Item& a,const Item& b){return rank(a)<rank(b);});
 if(settings.home_order.empty())return;
 auto place=[](const Item& l){const auto at=(","+settings.home_order+",").find(std::string(",")+l.base.id+",");return at==std::string::npos?std::string::npos:at;};
 std::stable_sort(libraries.begin(),libraries.end(),[&](const Item& a,const Item& b){return place(a)<place(b);});
}
// Settings changed Home's order: load it again.
static bool home_dirty=false;
// The Downloads page (below): Settings > System opens it too.
static void downloads_screen();
// What Options downloads from a library: one file, or all of an album, season or series.
static bool downloadable(const char* t){for(const char* k:{"Movie","Episode","Video","Audio","MusicAlbum","Season","Series"})if(!strcmp(t,k))return true;return false;}
enum SettingSection { SEC_PLAYBACK, SEC_SUBTITLES, SEC_LIVETV, SEC_DISPLAY, SEC_ACCOUNT, SEC_SYSTEM, SEC__COUNT };
enum SettingId { SET_QUALITY, SET_HD1080, SET_RESUME, SET_SKIP_INTRO, SET_SKIP_OUTRO, SET_METHOD, SET_STATS, SET_SUB_DRAW, SET_SUB_FONT, SET_SUB_COLOUR, SET_SUB_SIZE, SET_SUB_POS, SET_GUIDE_UPDATE, SET_GUIDE_AUTO, SET_GUIDE_URL, SET_ONNOW, SET_SHARE, SET_THEME, SET_LANGUAGE, SET_HOME_ORDER, SET_SAVER, SET_SAVER_DELAY, SET_SIGN_OUT, SET_DOWNLOADS, SET_DOWNLOAD_TO, SET_UPDATE, SET_ABOUT, SET_DEBUG, SET_EXIT };
struct SettingDef { SettingId id; SettingSection section; const char* label; const char* description; bool action; };
static const SettingDef SETTING_ROWS[]={
 {SET_QUALITY,SEC_PLAYBACK,"Quality","The highest bitrate the server streams at. Lower it if playback\nstops to buffer; raise it for a sharper picture on a fast network.",false},
 {SET_HD1080,SEC_PLAYBACK,"1080p Playback (Alpha)","Ask the server for full 1920x1080 video instead of 720p.\nSharper, but needs more bandwidth. Still experimental.",false},
 {SET_RESUME,SEC_PLAYBACK,"Resume playback","Start films and episodes where you left off.\nOff always plays them from the beginning.",false},
 {SET_SKIP_INTRO,SEC_PLAYBACK,"Skip Intros","Films and shows: Auto jumps past the intro; Button shows Skip Intro (Triangle).\nNeeds intro markers on the server (Jellyfin 10.10+, e.g. Intro Skipper).",false},
 {SET_SKIP_OUTRO,SEC_PLAYBACK,"Skip Credits","Shows: at the credits, Auto goes on to the next episode; Button shows\nSkip to Next Episode (Triangle). Needs credits markers on the server.",false},
 {SET_METHOD,SEC_PLAYBACK,"Playback method","Auto plays files the PS4 can decode straight from the server, and has the\nserver convert the rest. Always transcode converts everything (slower to start).",false},
 {SET_STATS,SEC_PLAYBACK,"Playback Statistics","Show the codec, frame rate, dropped frames, buffer and how the file is played\n(direct or converted) over anything playing. R3 turns it on and off while playing.",false},
 // The PS3's Subtitles section; its font and colour rows keep its words.
 {SET_SUB_DRAW,SEC_SUBTITLES,"Draw Subtitles","Console draws subtitles over the original file, so a film with them still plays\ndirectly. Server burns them into the picture, which means converting the video.",false},
 {SET_SUB_FONT,SEC_SUBTITLES,"Subtitle Font","The typeface subtitles are drawn in.\nLeft and Right step through the choices.",false},
 {SET_SUB_COLOUR,SEC_SUBTITLES,"Subtitle Colour","The colour subtitles are drawn in.\nWhite is the broadcast default; the others are softer.",false},
 {SET_SUB_SIZE,SEC_SUBTITLES,"Subtitle Size","How big text subtitles are drawn.\nDisc (PGS) subtitles keep the size they were made at.",false},
 {SET_SUB_POS,SEC_SUBTITLES,"Subtitle Position","How far up the screen text subtitles sit.\nRaise them if your TV crops the bottom of the picture.",false},
 {SET_ONNOW,SEC_LIVETV,"On Now on Home","A Home row of what's on Live TV now: the show, its episode and times.\nUses the server's guide, else the one downloaded here.",false},
 {SET_GUIDE_UPDATE,SEC_LIVETV,"Update Guide","",true},
 {SET_GUIDE_AUTO,SEC_LIVETV,"Auto-Update Guide","At launch, update the guide in the background when it is over 12 hours old.\nOff: only Update Guide does.",false},
 {SET_GUIDE_URL,SEC_LIVETV,"Guide Address","",true},
 {SET_THEME,SEC_DISPLAY,"Theme","The interface colour theme.\nJellywave is the default; extra .ini themes appear here too.",false},
 {SET_LANGUAGE,SEC_DISPLAY,"Language","The language the menus are shown in.\nAuto follows the PS4's own language setting.",false},
 {SET_HOME_ORDER,SEC_DISPLAY,"Home Order","The order of your libraries on Home. Default: Live TV, Films, Shows,\nthen the rest. X to put them in your own order.",true},
 {SET_SAVER,SEC_DISPLAY,"Screensaver","After a few idle minutes, Artwork fills the screen with backdrops\nfrom Home. Off never starts it.",false},
 {SET_SAVER_DELAY,SEC_DISPLAY,"Screensaver Delay","How long the menus wait, untouched, before the screensaver\nstarts: 30 seconds to 30 minutes.",false},
 {SET_SHARE,SEC_ACCOUNT,"Share Sign-in","On: this console's users with no sign-in of their own use this account.\nOne account can be shared; users signed in to their own keep it.",false},
 {SET_SIGN_OUT,SEC_ACCOUNT,"Log Out","Sign out of this Jellyfin account.\nYou will need to log in again to browse your library.",true},
 {SET_DOWNLOADS,SEC_SYSTEM,"Downloads","What is downloading and what is saved. X opens it: play, delete or stop\na download.",true},
 {SET_DOWNLOAD_TO,SEC_SYSTEM,"Save Downloads To","Where films and episodes you download are saved. A USB drive needs GoldHEN 2.3\nor later; without a drive plugged in they go to the console.",false},
 {SET_UPDATE,SEC_SYSTEM,"Software Update","Checked at every launch. X checks again, and downloads a new version\nto /data/pkg when there is one; install it from the Package Installer.",true},
 {SET_ABOUT,SEC_SYSTEM,"About","The version, who made the app, and the licences of\neverything in it.",true},
 {SET_DEBUG,SEC_SYSTEM,"Debug Logging","Write a diagnostic log to /data/JellyFin-PS4-logs (never passwords\nor tokens). Turn it on when reporting a problem.",false},
 {SET_EXIT,SEC_SYSTEM,"Exit application","Close Jellyfin [PS] and return to the PS4 home screen.",true},
};
static const struct { const char* label; SettingsIcon icon; } SETTING_SECTIONS[SEC__COUNT]={{"Playback",SICON_PLAYBACK},{"Subtitles",SICON_PLAYBACK},{"Live TV",SICON_PLAYBACK},{"Display",SICON_DISPLAY},{"Account",SICON_ACCOUNT},{"System",SICON_SYSTEM}};
static std::vector<const SettingDef*> section_rows(int section){std::vector<const SettingDef*> rows;for(const auto& r:SETTING_ROWS)if(r.section==section)rows.push_back(&r);return rows;}
static SettingsCategoryView section_view(int section){
 SettingsCategoryView v;v.label=T(SETTING_SECTIONS[section].label);v.icon=SETTING_SECTIONS[section].icon;
 for(const auto* r:section_rows(section)){if(!v.summary.empty())v.summary+="  \xC2\xB7  ";v.summary+=T(r->label);}
 return v;
}
static SettingsRowView setting_view(const SettingDef& r){
 SettingsRowView v;v.label=T(r.label);v.description=T(r.description);v.action=r.action;
 switch(r.id){
 case SET_QUALITY:v.value=TF("%d Mbps",settings.bitrate/1000000);break;
 case SET_HD1080:v.value=T(settings.hd1080?"On":"Off");v.lit=settings.hd1080;break;
 case SET_STATS:v.value=T(settings.stats?"On":"Off");v.lit=settings.stats;break;
 case SET_RESUME:v.value=T(settings.resume?"On":"Off");v.lit=settings.resume;break;
 // The guide: its state under Update Guide, its address under Guide Address.
 case SET_GUIDE_UPDATE:v.description=guide_status()+"\n"+T("X downloads the guide now. Anyone signed in can update it.");break;
 case SET_GUIDE_AUTO:v.value=T(settings.guide_auto?"On":"Off");v.lit=settings.guide_auto;break;
 case SET_ONNOW:v.value=T(settings.home_onnow?"On":"Off");v.lit=settings.home_onnow;break;
 case SET_SHARE:{const int s=share_state();
  v.value=T(s==SHARE_MINE?"On":s==SHARE_USING?"Shared with you":s==SHARE_OTHER?"Another account is shared":"Off");v.lit=s==SHARE_MINE;v.dim=s==SHARE_USING||s==SHARE_OTHER;
  if(s==SHARE_USING)v.description=std::string(T("You are using an account another user of this console shares."))+"\n"+T("Log Out, then sign in, to use your own.");
  if(s==SHARE_OTHER)v.description=std::string(T("Another user of this console already shares their account."))+"\n"+T("They can turn it off in their Settings; one account can be shared.");
  break;}
 case SET_GUIDE_URL:{bool playlist=false;const std::string a=guide_address(&playlist);
  v.description=a.empty()?std::string(T("Not set. Taken from your playlist when it names its guide (url-tvg);"))+"\n"+T("X to enter an XMLTV address (.xml or .xml.gz) yourself."):
   std::string(T(playlist?"From your playlist:":"Entered:"))+" "+a+"\n"+T("X to change it; clear it to use the playlist's own guide.");break;}
 case SET_SKIP_INTRO:case SET_SKIP_OUTRO:{
  // Every account asks the server for markers. When an admin account shows
  // there is no marker plugin, say what still works: named chapters.
  const int s=r.id==SET_SKIP_INTRO?settings.skip_intro:settings.skip_outro;v.value=T(s==SKIP_AUTO?"Auto":s==SKIP_BUTTON?"Button":"Off");v.lit=s==SKIP_AUTO;
  if(segments_supported()==0)v.description=T("No intro skipping plugin was found on your server, so only chapters named Intro\nor Credits are skipped. Install Intro Skipper (and scan) for every episode.");
  break;}
 case SET_SUB_DRAW:v.value=T(settings.sub_console?"Console":"Server");v.lit=settings.sub_console;break;
 // The face and look apply to what the console draws.
 case SET_SUB_FONT:v.value=subtitle_font_label(settings.sub_font);v.lit=settings.sub_font!=0;v.dim=!settings.sub_console;break;
 case SET_SUB_COLOUR:v.value=T(subtitle_colour_label(settings.sub_colour));v.lit=settings.sub_colour!=0;v.dim=!settings.sub_console;break;
 case SET_SUB_SIZE:v.value=T(subtitle_size_label(settings.sub_size));v.lit=settings.sub_size!=SUBSIZE_DEFAULT;v.dim=!settings.sub_console;break;
 case SET_SUB_POS:v.value=T(subtitle_position_label(settings.sub_pos));v.lit=settings.sub_pos!=SUBPOS_DEFAULT;v.dim=!settings.sub_console;break;
 case SET_METHOD:v.value=T(settings.method==PLAY_DIRECT_FILE?"Direct file":settings.method==PLAY_TRANSCODE?"Always transcode":"Auto");break;
 case SET_THEME:v.value=theme_current_name();break;
 case SET_LANGUAGE:v.value=language_label();break;
 case SET_SAVER:v.value=T(settings.saver?"Artwork":"Off");v.lit=settings.saver;break;
 case SET_SAVER_DELAY:v.value=screensaver_delay_label();v.dim=!settings.saver;break;
 case SET_DEBUG:v.value=T(settings.debug_log?"On":"Off");v.lit=settings.debug_log;break;
 case SET_DOWNLOADS:{const DownloadStatus s=download_status();if(s.active)v.value=s.total?TF("Downloading %d%%",(int)(100.0*s.got/s.total)):T("Downloading...");break;}
 case SET_DOWNLOAD_TO:{v.value=T(settings.download_usb?"USB drive":"Console");const std::string s=usb_status();if(!s.empty())v.description=std::string(T(s.c_str()))+"\n"+T("Downloads already saved stay where they are.");break;}
 case SET_UPDATE:{const int s=update_state();v.value=s==UPD_CHECKING?T("Checking..."):s==UPD_CURRENT?T("Up to date"):s==UPD_AVAILABLE?TF("Version %s available",update_version().c_str()):s==UPD_FAILED?T("Check failed"):"";v.lit=s==UPD_AVAILABLE;v.action=false;break;}
 default:break;
 }
 return v;
}
// Left / Right (and X on a value row). Returns false when nothing changed.
static bool setting_step(SettingId id,int dir){
 switch(id){
 case SET_QUALITY:{const int rates[]={2000000,4000000,8000000,12000000,20000000};int n=0;for(int i=0;i<5;i++)if(rates[i]==settings.bitrate)n=i;settings.bitrate=rates[(n+dir+5)%5];break;}
 case SET_HD1080:settings.hd1080=!settings.hd1080;break;
 case SET_STATS:settings.stats=!settings.stats;break;
 case SET_RESUME:settings.resume=!settings.resume;break;
 case SET_GUIDE_AUTO:settings.guide_auto=!settings.guide_auto;break;
 case SET_ONNOW:settings.home_onnow=!settings.home_onnow;home_dirty=true;break;
 // Kept beside the users' folders, not in settings.json.
 case SET_SHARE:return share_set(share_state()!=SHARE_MINE);
 case SET_SKIP_INTRO:settings.skip_intro=(settings.skip_intro+dir+3)%3;break;
 case SET_SKIP_OUTRO:settings.skip_outro=(settings.skip_outro+dir+3)%3;break;
 case SET_METHOD:settings.method=(settings.method+dir+3)%3;break;
 case SET_SUB_DRAW:settings.sub_console=!settings.sub_console;break;
 case SET_SUB_FONT:if(!settings.sub_console)return false;settings.sub_font=(settings.sub_font+dir+SUBFONT_COUNT)%SUBFONT_COUNT;break;
 case SET_SUB_COLOUR:if(!settings.sub_console)return false;settings.sub_colour=(settings.sub_colour+dir+SUBCOLOUR_COUNT)%SUBCOLOUR_COUNT;break;
 case SET_SUB_SIZE:if(!settings.sub_console)return false;settings.sub_size=(settings.sub_size+dir+SUBSIZE_COUNT)%SUBSIZE_COUNT;break;
 case SET_SUB_POS:if(!settings.sub_console)return false;settings.sub_pos=(settings.sub_pos+dir+SUBPOS_COUNT)%SUBPOS_COUNT;break;
 case SET_THEME:theme_step(dir);return true;   // the theme keeps its own file
 case SET_LANGUAGE:language_step(dir);break;
 case SET_SAVER:settings.saver=!settings.saver;break;
 case SET_SAVER_DELAY:if(!settings.saver)return false;screensaver_delay_step(dir);break;
 case SET_DOWNLOAD_TO:settings.download_usb=!settings.download_usb;break;
 case SET_DEBUG:if(settings.debug_log)plog("Debug logging turned off");settings.debug_log=!settings.debug_log;if(settings.debug_log)plog("Debug logging turned on");break;
 default:return false;
 }
 if(!save_settings()){last_error=T("Unable to save settings");error_screen();}
 return true;
}
static bool confirm(const char* question,const char* detail,const char* yes,const std::function<void()>& under){
 wait_release();for(;;){under();draw_confirm(T(question),T(detail),yes);present();const auto b=press();if(b&ORBIS_PAD_BUTTON_CROSS){wait_release();return true;}if(b&ORBIS_PAD_BUTTON_CIRCLE){wait_release();return false;}}
}
// Software Update: offer the new version, download it with a progress bar,
// then say where it is and how to install it. `under` redraws the screen
// beneath the panel.
static void update_screen(const std::function<void()>& under){
 UiInputScope input_scope;wait_release();
 // The offer.
 for(;;){under();draw_update_panel(TF("Version %s is available",update_version().c_str()),T("Download it now? You install it afterwards from the Package Installer."),-1,"Download","Not now");present();
  const auto b=press();if(b&ORBIS_PAD_BUTTON_CIRCLE){wait_release();return;}if(b&ORBIS_PAD_BUTTON_CROSS)break;}
 for(;;){
  update_download_start();
  while(update_download_state()==DL_RUNNING){
   uint64_t got=0,total=0;update_download_progress(got,total);
   char sizes[64];snprintf(sizes,sizeof sizes,total?"%.1f MB / %.1f MB":"%.1f MB",got/1048576.0,total/1048576.0);
   under();draw_update_panel(T("Downloading update"),sizes,total?(float)got/total:0.0f,nullptr,"Cancel");present();
   if(press()&ORBIS_PAD_BUTTON_CIRCLE)update_download_cancel();
  }
  const int s=update_download_state();if(s==DL_IDLE){wait_release();return;}   // cancelled
  const bool ok=s==DL_DONE;wait_release();
  for(;;){
   under();
   if(ok)draw_update_panel(T("Update downloaded"),std::string(T("Saved to"))+" " UPDATE_FILE "\n"+T("Install it from the Package Installer, then start Jellyfin [PS] again."),-1,"OK",nullptr);
   else{draw_update_panel(T("Download failed"),T(update_error().c_str()),-1,"Try again","Close");}
   present();const auto b=press();
   if(ok&&(b&(ORBIS_PAD_BUTTON_CROSS|ORBIS_PAD_BUTTON_CIRCLE))){wait_release();return;}
   if(!ok&&(b&ORBIS_PAD_BUTTON_CIRCLE)){wait_release();return;}
   if(!ok&&(b&ORBIS_PAD_BUTTON_CROSS))break;
  }
 }
}
// Settings › Home Order: the libraries in their Home order. X picks one up,
// Up / Down carry it, X puts it down; Triangle (after a question) goes back
// to the default order. Each change is saved as it is made.
static void home_order_screen(){
 UiInputScope input_scope;notice("Loading libraries...");
 Page views;if(!fetch_page("",0,"",0,views)){error_screen();return;}
 std::vector<Item> libs=views.items;order_libraries(libs);
 const int n=(int)libs.size();if(!n)return;
 SettingsCategoryView category;category.label=T("Home Order");category.icon=SICON_DISPLAY;
 int row=0,held=-1;wait_release();
 auto save=[&]{std::string order;for(const auto& l:libs){if(!order.empty())order+=",";order+=l.base.id;}settings.home_order=order;
  if(!save_settings()){last_error=T("Unable to save settings");error_screen();}home_dirty=true;};
 auto views_of=[&]{std::vector<SettingsRowView> rows;
  for(int i=0;i<n;++i){SettingsRowView v;v.label=libs[i].base.name;v.value=std::to_string(i+1);v.reorder=true;v.held=held==i;v.lit=held==i;
   v.description=held>=0?T("Up / Down move it; X puts it down here."):T("X picks a library up to move it. Triangle puts back the default order:\nLive TV, Films, Shows, then the rest.");rows.push_back(v);}
  return rows;};
 for(;;){
  const auto rows=views_of();draw_settings_rows(category,rows,row);present();const auto b=press();
  const int dir=(b&ORBIS_PAD_BUTTON_UP)?-1:(b&ORBIS_PAD_BUTTON_DOWN)?1:0;
  if(dir&&held>=0){const int to=row+dir;if(to>=0&&to<n){std::swap(libs[row],libs[to]);row=held=to;}}
  else if(dir)row=(row+dir+n)%n;
  if(b&ORBIS_PAD_BUTTON_CROSS){if(held<0)held=row;else{held=-1;save();}}
  if((b&ORBIS_PAD_BUTTON_TRIANGLE)&&held<0&&confirm("Use the default order?","Live TV, Films, Shows, then your other libraries.","Default order",[&]{draw_settings_rows(category,rows,row);})){
   settings.home_order.clear();libs=views.items;order_libraries(libs);if(!save_settings()){last_error=T("Unable to save settings");error_screen();}home_dirty=true;}
  if(b&ORBIS_PAD_BUTTON_CIRCLE){if(held>=0){held=-1;save();}wait_release();return;}
 }
}
// Returns the tab L1 / R1 asked for (0 Home, 1 Search), else -1.
static int settings_screen(){
 UiInputScope input_scope;int section=-1,category=0,row=0;wait_release();
 for(;;){
  if(section<0){
   std::vector<SettingsCategoryView> categories;for(int i=0;i<SEC__COUNT;++i)categories.push_back(section_view(i));
   const std::string account=std::string(T("Account"))+": "+(g_username[0]?g_username:T("(unknown)"))+(g_session_shared?std::string(" (")+T("shared")+")":"")+"  \xC2\xB7  "+(g_server[0]?g_server:T("(no server)"));
   std::string version=JF_BUILD_VERSION;if(version.size()>1&&version[0]=='0')version.erase(0,1);
   draw_settings_categories(categories,category,account,TF("JellyFin [PS] %s \xC2\xB7 built %s",version.c_str(),__DATE__));present();
   const auto b=press();if(b&ORBIS_PAD_BUTTON_L1)return 1;if(b&ORBIS_PAD_BUTTON_R1)return 0;
   if(b&ORBIS_PAD_BUTTON_UP)category=(category+SEC__COUNT-1)%SEC__COUNT;if(b&ORBIS_PAD_BUTTON_DOWN)category=(category+1)%SEC__COUNT;
   if(b&(ORBIS_PAD_BUTTON_CROSS|ORBIS_PAD_BUTTON_RIGHT)){section=category;row=0;wait_release();}
   if(b&ORBIS_PAD_BUTTON_CIRCLE)return -1;
   continue;
  }
  const auto defs=section_rows(section);std::vector<SettingsRowView> rows;for(const auto* d:defs)rows.push_back(setting_view(*d));
  const auto category_view=section_view(section);
  draw_settings_rows(category_view,rows,row);present();
  const auto b=press();if(b&ORBIS_PAD_BUTTON_L1)return 1;if(b&ORBIS_PAD_BUTTON_R1)return 0;
  const int n=(int)defs.size();
  if(b&ORBIS_PAD_BUTTON_UP)row=(row+n-1)%n;if(b&ORBIS_PAD_BUTTON_DOWN)row=(row+1)%n;
  if(b&ORBIS_PAD_BUTTON_CIRCLE){section=-1;wait_release();continue;}
  const SettingDef& d=*defs[row];
  if(b&(ORBIS_PAD_BUTTON_LEFT|ORBIS_PAD_BUTTON_RIGHT))setting_step(d.id,b&ORBIS_PAD_BUTTON_LEFT?-1:1);
  if(b&ORBIS_PAD_BUTTON_CROSS){
   if(!d.action){setting_step(d.id,1);continue;}
   if(d.id==SET_ABOUT){about_screen();wait_release();}
   if(d.id==SET_DOWNLOADS){downloads_screen();wait_release();}
   if(d.id==SET_HOME_ORDER){home_order_screen();wait_release();}
   if(d.id==SET_GUIDE_UPDATE)guide_update_now();
   if(d.id==SET_GUIDE_URL){std::string url=settings.guide_url;
    if(keyboard(T("Guide address (XMLTV)"),url,false,KeyboardType::Url)){while(!url.empty()&&url.back()==' ')url.pop_back();settings.guide_url=url;save_settings();guide_update_now();}
    wait_release();}
   if(d.id==SET_UPDATE){if(update_state()==UPD_AVAILABLE)update_screen([&]{draw_settings_rows(category_view,rows,row);});else update_check_start();}
   if(d.id==SET_SIGN_OUT&&confirm("Log out of this account?","You'll need to sign in again to browse your library.","Log Out",[&]{draw_settings_rows(category_view,rows,row);})){facts_stop();art_stop();page_cache_stop();livetv_stop();logout();return -1;}
   if(d.id==SET_EXIT){running=false;return -1;}
  }
 }
}
// How playback ended: stopped (Circle, an error), the end of the stream, or a
// skip to the next / previous track of an album.
enum PlayEnd { PLAY_STOPPED, PLAY_ENDED, PLAY_NEXT, PLAY_PREVIOUS, PLAY_JUMP };
// Where a track sits in its album (the Now Playing screen), or an episode in
// its series: what comes next, and whether L1 / R1 can go back or on.
// Music's queue (PS3): its tracks' names in play order and the next few,
// shuffle -- Triangle flips it and on_shuffle rearranges what is left -- and
// the track the queue screen (Options) chose, with PLAY_JUMP.
struct PlayQueue { int track=0,tracks=0; bool has_prev=false,has_next=false; std::string up_next;
 std::vector<std::string> names,upcoming; bool shuffle=false; int jump=-1; std::function<void(PlayQueue&)> on_shuffle; };
// A track switch restarts the stream where it was, whatever the Resume setting.
static bool play_resume_once=false;
static std::string audio_chip(const std::string& label);
static PlayEnd play(Item item,int audio,int subtitle,const std::string& source,const std::string& audio_label="",const std::string& subtitle_label="",PlayQueue* queue=nullptr){
 const bool resume_on=settings.resume||play_resume_once;
 // The subtitle delay (Options) lasts for this video, through a track switch or
 // a fallback, and for a run of episodes (play_episodes clears it once).
 if(!queue&&!play_resume_once)player_subtitle_delay(0);
 play_resume_once=false;
 struct UsbPollHold{UsbPollHold(){usb_poll_hold(true);}~UsbPollHold(){usb_poll_hold(false);}} usb_poll_held;
 UiInputScope input_scope;ScreensaverInhibit no_saver;++play_generation;page_cache_clear();std::string url,session,source_id;
 const bool live=!strcmp(item.base.type,"TvChannel"),audio_only=!strcmp(item.base.type,"Audio");
 // The PS3 player HUD: title, play state, progress and times. Left/Right move
 // a scrub target along the bar (holding accelerates); the seek happens once
 // the target settles, so a run of presses is one request to the server.
 PlayerOsd osd;osd.live=live;osd.audio_only=audio_only;osd.duration=item.duration;osd.audio=audio_label;osd.subtitles=subtitle_label;
 if(!strcmp(item.base.type,"Episode")&&!item.series.empty()){osd.title=item.series;char code[32]="";if(item.episode)snprintf(code,sizeof code,"S%d:E%d - ",item.season,item.episode);osd.subtitle=code+std::string(item.base.name);}
 else if(audio_only){osd.title=item.base.name;osd.subtitle=item.artist;osd.album=item.album;if(item.year)osd.album+=(osd.album.empty()?"":"  \xC2\xB7  ")+std::to_string(item.year);if(queue){osd.track=queue->track;osd.tracks=queue->tracks;osd.up_next=queue->up_next;osd.upcoming=queue->upcoming;osd.shuffle=queue->shuffle;}}
 else{osd.title=item.base.name;if(item.year)osd.subtitle=std::to_string(item.year);}
 if(!audio_only&&queue){osd.has_prev=queue->has_prev;osd.has_next=queue->has_next;osd.up_next=queue->up_next;}
 const bool series=osd.has_prev||osd.has_next;
 // Live TV: what is on now and next, from the guide (refreshed every few seconds).
 uint64_t guide_at=0;
 auto guide_line=[&]{GuideNow g;if(!guide_now_next(item.base.name,g)){osd.subtitle.clear();return;}
  std::string line;
  if(!g.now.empty()){const long left=(long)(g.now_stop-time(nullptr))/60;line=g.now+"  \xC2\xB7  "+TF("%ld min left",std::max(1L,left));}
  if(!g.next.empty())line+=(line.empty()?"":"  \xC2\xB7  ")+std::string(T("Next"))+": "+g.next;
  osd.subtitle=line;};
 // Music: the track's own cover, else its album's.
 if(audio_only){load_art(item.base.id);if(!item.album_id.empty())load_art(item.album_id);music_viz_reset();}
 // The PS3 buffering screen from Play to the first frame. Preparing (the
 // server's PlaybackInfo) runs on a worker while the ring turns.
 buffering_begin(item,osd.subtitle.empty()||audio_only?osd.title:osd.title+"  \xC2\xB7  "+osd.subtitle);
 if(settings.debug_log)plog(("Playback: starting; "+resource_report()).c_str());
 const uint64_t play_pressed=mono_ms();bool prepared=false;std::vector<MediaSegment> segments;std::vector<bool> segment_done;
 // A download plays from its file: no server, no progress reports.
 const bool offline=!item.local.empty();
 std::vector<PlayerSubtitleFile> side_subs;TrickplayInfo trick;std::vector<PlayerChapter> chapters;
 buffering_run([&]{if(offline){url=item.local;for(const auto& f:local_subtitle_files(item.local))side_subs.push_back({f.url,f.label,f.lang});prepared=true;return;}prepared=playback_url(item,audio,subtitle,source,url,session,source_id);
  if(prepared&&!live&&!audio_only&&(settings.skip_intro||settings.skip_outro))segments=fetch_segments(item.base.id);
  // Seek preview thumbnails, when the server has made them (Jellyfin 10.9+).
  if(prepared&&!live&&!audio_only)fetch_trickplay(item.base.id,source_id,trick);
  // Chapters, with the server's pictures of them; a file's own are read once it plays.
  if(prepared&&!live&&!audio_only&&!offline)chapters=fetch_chapters(item.base.id);});
 if(!chapters.empty())plog(("Playback: "+std::to_string(chapters.size())+" chapters from the server").c_str());
 segment_done.assign(segments.size(),false);
 // Seek previews: the server's trickplay, else frames from the file itself --
 // the one playing (USB, a download, direct play), or for a transcode the
 // original, which can be sought anywhere.
 if(trick.count||live||audio_only||!prepared)trickplay_begin(trick);
 else if(offline||playback_is_static())trickplay_begin_file(url);
 else if(!source_id.empty())trickplay_begin_file(std::string(g_server)+"/Videos/"+encode(item.base.id)+"/stream?static=true&MediaSourceId="+encode(source_id)+"&ApiKey="+encode(g_token));
 else trickplay_end();
 if(!segments.empty())plog(("Playback: "+std::to_string(segments.size())+" intro / credits markers").c_str());
 plog(("Playback: PlaybackInfo took "+std::to_string(mono_ms()-play_pressed)+" ms"+(settings.hd1080?" (1080p)":"")).c_str());
 if(!prepared){buffering_finish(false);end_playback(session);error_screen();return PLAY_STOPPED;}
 buffering_step(T("CONNECTING"),false,T("Cancel"));
 player_prefer_audio(offline?0:playback_audio_track());
 // The server's HLS conversion (every video transcode) is one playlist of the
 // whole film from 0:00, whatever start was asked for: its clock is the film's,
 // and resuming opens it at the resume point. Other conversions start where
 // asked, their clock from 0 there.
 const bool hls=!offline&&!live&&url.find(".m3u8")!=std::string::npos;
 const uint64_t resume_at=resume_on&&!live?item.resume:0;
 player_prefer_start(hls?resume_at:0);
 // A file with no server shows what it flags; from the server, the chosen track
 // or none. A transcode that starts part way in has its subtitle file's times
 // from the start of the film, the stream's from where it started.
 {const bool from_start=offline||playback_is_static()||hls;const uint64_t start=!from_start?resume_at:0;
  player_prefer_subtitle(offline?-1:playback_subtitle_track(),offline?std::string():playback_subtitle_url(),-(int64_t)start);
  player_subtitle_files(side_subs);
  if(!side_subs.empty())plog(("Playback: "+std::to_string(side_subs.size())+" subtitle file(s) beside it").c_str());}
 if(!player_open(url)){buffering_finish(false);end_playback(session);error_screen();return PLAY_STOPPED;}
 // A channel played directly gets 15 seconds before it falls back to the server.
 const bool remote=!offline&&playback_is_remote();const int start_limit=remote?15:45;
 bool paused=false,started=false,play_failed=false,cancelled=false,finished=false;PlayEnd skip=PLAY_STOPPED;time_t began=time(nullptr),last_report=began;bool reported=false;
 // A non-HLS transcode starts at the resume point, its clock from 0 there; an
 // HLS one was opened at it above; the original file is sought to it.
 const bool is_static=offline||playback_is_static();
 uint64_t base=!is_static&&!hls?resume_at:0;bool direct_resume_pending=is_static&&resume_on&&item.resume;
 // Audio and subtitles in the player (PS3 Triangle): the item's tracks, asked
 // for when the menu opens; picking one restarts the stream with it.
 static JFMediaSources track_sources;int track_source=0;bool restart=false;
 // A file on a USB drive or a download has no server to ask: the player knows
 // its tracks, and switches among them in place.
 std::vector<PlayerAudioTrack> local_tracks,local_subs;
 bool audio_checked=false,audio_fallback=false;
 // The server's chapters; a file played as it is (USB, a download, direct play)
 // may carry its own instead, read once it has loaded.
 osd.chapters=chapters;osd.item_id=item.base.id;bool chapters_checked=!osd.chapters.empty()||live||audio_only;
 auto open_local_tracks=[&]{local_tracks=player_audio_tracks();local_subs=player_subtitle_tracks();if(local_tracks.size()<2&&local_subs.empty())return false;
  osd.audio_names.clear();osd.audio_now=0;for(size_t i=0;i<local_tracks.size();++i){osd.audio_names.push_back(local_tracks[i].label);if(local_tracks[i].selected)osd.audio_now=(int)i;}
  osd.sub_names={T("Off")};osd.sub_now=0;for(size_t i=0;i<local_subs.size();++i){osd.sub_names.push_back(local_subs[i].label);if(local_subs[i].selected)osd.sub_now=(int)i+1;}
  osd.sub_sel=osd.sub_now;osd.audio_sel=osd.audio_now;osd.tracks_sub=local_tracks.size()<2;osd.tracks_open=true;return true;};
 auto open_tracks=[&]{if(offline)return open_local_tracks();Item fresh;if(!fetch_detail(item,fresh))return false;memset(&track_sources,0,sizeof track_sources);jellyfin_parse_media_sources(responseBuffer,&track_sources);
  if(!track_sources.n_sources)return false;track_source=0;for(int i=0;i<track_sources.n_sources;++i)if(source==track_sources.source[i].id||source_id==track_sources.source[i].id)track_source=i;
  const JFTracks& t=track_sources.source[track_source].tracks;
  osd.audio_names.clear();for(int i=0;i<t.n_audio;++i)osd.audio_names.push_back(t.audio[i].label);
  osd.sub_names={T("Off")};for(int i=0;i<t.n_subs;++i)osd.sub_names.push_back(t.subs[i].label);
  osd.audio_now=t.default_audio>=0&&t.default_audio<t.n_audio?t.default_audio:0;if(audio>=0)for(int i=0;i<t.n_audio;++i)if(t.audio[i].index==audio)osd.audio_now=i;
  osd.sub_now=0;if(subtitle>=0)for(int i=0;i<t.n_subs;++i)if(t.subs[i].index==subtitle)osd.sub_now=i+1;
  osd.audio_sel=osd.audio_now;osd.sub_sel=osd.sub_now;osd.tracks_sub=osd.audio_names.empty();osd.tracks_open=true;return true;};
 uint64_t osd_until=now_ms()+5000,target=0,scrub_at=0,hold_until=0;bool scrubbing=false;int scrub_presses=0;
 bool picture=false,picture_move=false;uint64_t viz_toast_until=0,tri_since=0;bool tri_down=false,tri_used=false,volume_changed=false,volume_active=false;uint64_t volume_until=0,skip_toast_until=0;std::string skip_toast;int control=-1;
 uint64_t reconnect_at=0,reconnect_us=0,reconnect_window=0;int reconnects=0;
 // Playback statistics (R3, or Settings > Playback): what is playing and how,
 // refreshed twice a second. Frames shown per second are counted here.
 std::vector<PlayerStatLine> stats;uint64_t stats_at=0,fps_at=now_ms();int frames_shown=0;double shown_fps=0;
 auto stat_lines=[&]{
  std::vector<PlayerStatLine> out;
  const std::string method=offline?std::string("Direct play (from the file)"):playback_method();
  out.push_back({"Playing",method.empty()?std::string("Unknown"):method});
  if(!offline&&!playback_reasons().empty())out.push_back({"Converted for",playback_reasons()});
  const bool download=offline&&(item.local.find("/downloads/")!=std::string::npos||item.local.find("/JellyFin/")!=std::string::npos);
  out.push_back({"Source",offline?(download?std::string("Download"):std::string("USB drive")):remote?std::string("The channel's own stream"):std::string("Jellyfin server")});
  if(!offline&&!remote){char limit[64];snprintf(limit,sizeof limit,"%d Mbps,  %s",settings.bitrate/1000000,settings.hd1080?"1080p":"720p");out.push_back({"Limits",limit});}
  for(auto& line:player_stats())out.push_back(line);
  if(!audio_only){char fps[32];snprintf(fps,sizeof fps,"%.1f fps",shown_fps);
   for(size_t i=0;i<out.size();++i)if(out[i].label=="Frame rate"){out.insert(out.begin()+i+1,{"On screen",fps});break;}}
  std::string memory=resource_report();if(memory.rfind("free memory ",0)==0)memory=memory.substr(12)+" free";
  out.push_back({"Memory",memory});
  return out;};
 wait_release();
 for(;;){
  bool got=player_draw();auto decoder_error=player_error();if(!decoder_error.empty()){last_error=decoder_error;play_failed=true;break;}
  if(got||player_has_audio())started=true;
  if(buffering_active()){
   if(started){
    // Hold the first frame while the ring closes and the screen fades, as
    // the PS3 does, so nothing plays under it.
    plog(("Playback: playing "+std::to_string(mono_ms()-play_pressed)+" ms after Play").c_str());
    player_pause(true);buffering_finish(true);player_pause(false);osd_until=now_ms()+5000;continue;
   }
   if(player_loaded()){buffering_step(T("BUFFERING"),true,T("Cancel"));buffering_progress((float)(player_cache_seconds()/2.0));}
   buffering_frame();present();
   if(press()&ORBIS_PAD_BUTTON_CIRCLE){cancelled=true;break;}
   if(time(nullptr)-began>start_limit){last_error=T("Decoder could not start this stream within 45 seconds");break;}
   continue;
  }
  if(started&&direct_resume_pending){player_seek(item.resume);direct_resume_pending=false;}
  const uint64_t now=now_ms();uint64_t pos=base+player_time(),shown=pos;
  // A file on a USB drive has no server to say how long it is. Without a length
  // the bar stays empty and a seek can land past the end, which ends playback.
  if(offline&&!item.duration){const uint64_t length=player_duration_ms();if(length){item.duration=length;osd.duration=length;}}
  // A file whose sound the player cannot decode plays silently: the server can
  // convert the sound, so go back to it from here. A USB file has only this
  // player, so it says why there is no sound and goes on with the picture.
  if(started&&!chapters_checked&&player_loaded()){chapters_checked=true;
   if(is_static){auto own=player_chapters();if(own.size()>=2){osd.chapters=own;plog(("Playback: "+std::to_string(own.size())+" chapters in the file").c_str());}}}
  if(started&&!audio_checked&&!live&&player_audio_failed()){audio_checked=true;
   plog("Playback: the audio track could not be decoded or output");
   if(is_static&&!offline){audio_fallback=true;break;}
   skip_toast=T("This audio format can't be played");skip_toast_until=now+6000;}
  // While an asynchronous seek lands, keep showing where it is going.
  if(hold_until&&now<hold_until&&(pos+3000<target||pos>target+3000))shown=target;else hold_until=0;
  osd.position=shown;osd.target=target;osd.paused=paused;osd.started=started;osd.scrubbing=scrubbing;
  if(audio_only){osd.art=art_state(item.base.id)==1||item.album_id.empty()?item.base.id:item.album_id;float bands[MUSIC_VIZ_BANDS];music_viz_bands(bands);
   static float wave[688];music_viz_wave(wave,688);osd.viz=settings.viz;osd.viz_toast=now<viz_toast_until;draw_music_screen(osd,bands,MUSIC_VIZ_BANDS,wave,688);}
  const bool bar_shown=paused||scrubbing||volume_active||now<osd_until;
  if(bar_shown&&control<0&&!audio_only)control=live?OSD_VOLUME:OSD_SCRUB;
  if(!bar_shown)control=-1;
  if(live&&now>=guide_at){guide_at=now+5000;guide_line();}
  if(!audio_only){osd.control=control;osd.volume_active=volume_active||(live&&now<volume_until);osd.volume=settings.volume;osd.picture=settings.pic_aspect==PIC_FILL?"Fill":settings.pic_aspect==PIC_STRETCH?"Stretch":"Fit";
   if(bar_shown)draw_player_osd(osd);}
  if(got)++frames_shown;
  if(now-fps_at>=1000){shown_fps=frames_shown*1000.0/(double)(now-fps_at);frames_shown=0;fps_at=now;}
  if(settings.stats&&started){if(now>=stats_at){stats_at=now+500;stats=stat_lines();}draw_stats_panel(stats);}
  // Reconnecting after a stalled picture, until the first new frame.
  if(reconnect_at&&!player_last_frame_ms())buffering_overlay(reconnect_us,T("RECONNECTING"));
  if(picture){
   auto shift=[](int v,const char* pos,const char* neg){if(!v)return std::string(T("Centred"));const int a=v<0?-v:v;char n[24];snprintf(n,sizeof n," %d.%d%%",a/2,(a%2)*5);return std::string(T(v>0?pos:neg))+n;};
   const char* shape=settings.pic_aspect==PIC_FILL?"Fill":settings.pic_aspect==PIC_STRETCH?"Stretch":"Fit";
   draw_picture_banner(picture_move?std::string(T("Picture position"))+"   "+shift(settings.pic_x,"Right","Left")+"   "+shift(settings.pic_y,"Up","Down")+"   "+T(shape)
    :std::string(T("Picture size"))+"   "+T("Width")+" "+std::to_string(settings.pic_w)+"%   "+T("Height")+" "+std::to_string(settings.pic_h)+"%   "+T(shape),picture_move);
  }
  if(audio_only&&now<volume_until)draw_volume_banner(settings.volume);
  if(osd.tracks_open)draw_track_menu(osd);
  if(osd.chapters_open)draw_chapter_menu(osd);else if(osd.options_open)draw_options_menu(osd);
  // Intro / credits markers: the one playing now, not yet acted on.
  // Credits only count in a show with a next episode (they skip to it); a
  // film's are left alone.
  int seg_at=-1;if(started&&!scrubbing)for(size_t i=0;i<segments.size();++i)if(!segment_done[i]&&pos>=segments[i].start&&pos+1500<segments[i].end&&(!segments[i].outro||(series&&osd.has_next))){seg_at=(int)i;break;}
  const int seg_mode=seg_at<0?SKIP_OFF:segments[seg_at].outro?settings.skip_outro:settings.skip_intro;
  const bool seg_next=seg_at>=0&&segments[seg_at].outro;
  if(seg_mode==SKIP_BUTTON&&!picture)draw_skip_button(T(seg_next?"Skip to Next Episode":"Skip Intro"),true);
  if(now<skip_toast_until&&!picture)draw_skip_button(skip_toast,false);
  present();auto b=press();
  // R3 (the right stick pressed in) turns the statistics on and off, whatever
  // else is open; the choice is kept, as in Settings > Playback.
  if(b&ORBIS_PAD_BUTTON_R3){settings.stats=!settings.stats;stats_at=0;save_settings();plog(settings.stats?"Playback: statistics on":"Playback: statistics off");b&=~ORBIS_PAD_BUTTON_R3;}
  // Options while watching (as the PS4's own player): Chapters, Audio /
  // Subtitles, Picture, Playback Statistics. The menu, and the chapter list it
  // opens, have the buttons to themselves while open.
  auto skip_label=[](int mode){return std::string(T(mode==SKIP_AUTO?"Auto":mode==SKIP_BUTTON?"Button":"Off"));};
  auto build_options=[&]{osd.options.clear();
   // A show: its episodes either side, and how intros and credits are skipped.
   if(!live&&!audio_only&&osd.has_next)osd.options.push_back({"Next Episode",osd.up_next});
   if(!live&&!audio_only&&osd.has_prev)osd.options.push_back({"Previous Episode",""});
   if(!osd.chapters.empty())osd.options.push_back({"Chapters",TF("%d chapters",(int)osd.chapters.size())});
   if(!live)osd.options.push_back({"Audio / Subtitles",osd.subtitles.empty()?osd.audio:osd.audio+"  /  "+osd.subtitles});
   // Subtitles the console draws (not burned in by the server): their delay,
   // and for text their size and height, changed with Left / Right.
   if(const int drawn=player_subtitles_drawn()){osd.options.push_back({"Subtitle Delay",subtitle_delay_text(player_subtitle_delay_ms())});
    if(drawn==1){osd.options.push_back({"Subtitle Size",T(subtitle_size_label(settings.sub_size))});osd.options.push_back({"Subtitle Position",T(subtitle_position_label(settings.sub_pos))});}}
   osd.options.push_back({"Picture",T(settings.pic_aspect==PIC_FILL?"Fill":settings.pic_aspect==PIC_STRETCH?"Stretch":"Fit")});
   if(series){osd.options.push_back({"Skip Intros",skip_label(settings.skip_intro)});osd.options.push_back({"Skip Credits",skip_label(settings.skip_outro)});}
   osd.options.push_back({"Playback Statistics",T(settings.stats?"On":"Off")});
   osd.options_sel=std::max(0,std::min((int)osd.options.size()-1,osd.options_sel));};
  if(osd.chapters_open){
   const int n=(int)osd.chapters.size();
   if(n&&(b&ORBIS_PAD_BUTTON_UP))osd.chapter_sel=(osd.chapter_sel+n-1)%n;
   else if(n&&(b&ORBIS_PAD_BUTTON_DOWN))osd.chapter_sel=(osd.chapter_sel+1)%n;
   else if(n&&(b&ORBIS_PAD_BUTTON_CROSS)){
    const uint64_t to=osd.chapters[osd.chapter_sel].start;osd.chapters_open=osd.options_open=false;
    plog(("Playback: chapter "+std::to_string(osd.chapter_sel+1)+" of "+std::to_string(n)).c_str());
    // A transcode starts at the resume point; earlier positions are clamped to it.
    scrubbing=false;target=to<base?base:to;player_seek(to>base?to-base:0);hold_until=now+3000;osd_until=now+3000;}
   else if(b&ORBIS_PAD_BUTTON_CIRCLE){osd.chapters_open=false;osd.options_open=true;}   // back to Options
   else if(b&ORBIS_PAD_BUTTON_OPTIONS)osd.chapters_open=osd.options_open=false;
   if(osd.chapters_open||osd.options_open)osd_until=now+5000;b=0;
  }
  else if(osd.options_open){
   build_options();const int n=(int)osd.options.size();
   // The subtitle rows change with Left / Right (held, they repeat) and the menu
   // stays open; X puts the delay back in step, and steps size and height on.
   auto sub_step=[&](const std::string& what,int dir){
    if(what=="Subtitle Delay"){player_subtitle_delay(dir?subtitle_delay_step(player_subtitle_delay_ms(),dir):0);plog(("Playback: subtitle delay "+std::to_string(player_subtitle_delay_ms())+" ms").c_str());}
    else if(what=="Subtitle Size"){settings.sub_size=(settings.sub_size+(dir<0?-1:1)+SUBSIZE_COUNT)%SUBSIZE_COUNT;save_settings();player_subtitle_look();}
    else if(what=="Subtitle Position"){settings.sub_pos=(settings.sub_pos+(dir<0?-1:1)+SUBPOS_COUNT)%SUBPOS_COUNT;save_settings();player_subtitle_look();}
    else return false;
    build_options();return true;};
   if(b&ORBIS_PAD_BUTTON_UP)osd.options_sel=(osd.options_sel+n-1)%n;
   else if(b&ORBIS_PAD_BUTTON_DOWN)osd.options_sel=(osd.options_sel+1)%n;
   else if(b&(ORBIS_PAD_BUTTON_LEFT|ORBIS_PAD_BUTTON_RIGHT))sub_step(osd.options[osd.options_sel].first,(b&ORBIS_PAD_BUTTON_LEFT)?-1:1);
   else if((b&ORBIS_PAD_BUTTON_CROSS)&&sub_step(osd.options[osd.options_sel].first,0)){}
   else if(b&ORBIS_PAD_BUTTON_CROSS){const std::string what=osd.options[osd.options_sel].first;
    // The same as R1 / L1: the episode after or before, as the queue has them.
    if(what=="Next Episode"){osd.options_open=false;plog("Playback: next episode (Options)");skip=PLAY_NEXT;break;}
    if(what=="Previous Episode"){osd.options_open=false;plog("Playback: previous episode (Options)");skip=PLAY_PREVIOUS;break;}
    // Off -> Button -> Auto, kept as in Settings > Playback; it applies from the next marker.
    if(what=="Skip Intros"){settings.skip_intro=(settings.skip_intro+1)%3;save_settings();build_options();}
    else if(what=="Skip Credits"){settings.skip_outro=(settings.skip_outro+1)%3;save_settings();build_options();}
    else if(what=="Chapters"){osd.chapters_open=true;osd.chapter_now=std::max(0,chapter_at(osd.chapters,pos));osd.chapter_sel=osd.chapter_now;}
    else if(what=="Audio / Subtitles"){osd.options_open=false;if(!open_tracks()){skip_toast=T("No other tracks");skip_toast_until=now+2000;}}
    else if(what=="Picture"){osd.options_open=false;picture=true;picture_move=false;tri_down=buttons()&ORBIS_PAD_BUTTON_TRIANGLE;tri_used=true;}
    else if(what=="Playback Statistics"){settings.stats=!settings.stats;stats_at=0;save_settings();build_options();}}
   else if(b&(ORBIS_PAD_BUTTON_CIRCLE|ORBIS_PAD_BUTTON_OPTIONS))osd.options_open=false;
   osd_until=now+5000;b=0;
  }
  else if(!audio_only&&started&&!picture&&!osd.tracks_open&&(b&ORBIS_PAD_BUTTON_OPTIONS)){osd.options_sel=0;build_options();osd.options_open=true;osd_until=now+5000;b=0;}
  // Music's queue (Options): Up / Down choose a track, X plays it, Circle or
  // Options closes it. It has the buttons to itself while it is open.
  if(audio_only&&queue&&osd.queue_open){
   const int n=(int)osd.queue_names.size();
   if(b&ORBIS_PAD_BUTTON_UP)osd.queue_sel=(osd.queue_sel+n-1)%n;
   else if(b&ORBIS_PAD_BUTTON_DOWN)osd.queue_sel=(osd.queue_sel+1)%n;
   else if(b&ORBIS_PAD_BUTTON_CROSS){osd.queue_open=false;if(osd.queue_sel!=osd.track-1){queue->jump=osd.queue_sel;skip=PLAY_JUMP;break;}}
   else if(b&(ORBIS_PAD_BUTTON_CIRCLE|ORBIS_PAD_BUTTON_OPTIONS))osd.queue_open=false;
   b=0;
  }
  if(audio_only&&queue&&osd.tracks>1&&(b&ORBIS_PAD_BUTTON_OPTIONS)){osd.queue_names=queue->names;osd.queue_sel=std::max(0,osd.track-1);osd.queue_open=!osd.queue_names.empty();b=0;}
  // Shuffle (PS3 Triangle): the rest of the queue in a new order, or back in order.
  if(audio_only&&queue&&osd.tracks>1&&queue->on_shuffle&&(b&ORBIS_PAD_BUTTON_TRIANGLE)){
   queue->shuffle=!queue->shuffle;queue->on_shuffle(*queue);osd.shuffle=queue->shuffle;osd.track=queue->track;osd.up_next=queue->up_next;osd.upcoming=queue->upcoming;
   plog(queue->shuffle?"Music: shuffle on":"Music: shuffle off");b&=~ORBIS_PAD_BUTTON_TRIANGLE;}
  // Skip it: by itself (Auto) or with Triangle (Button). Credits go on to the
  // next episode.
  if(seg_at>=0&&!picture&&(seg_mode==SKIP_AUTO||(seg_mode==SKIP_BUTTON&&(b&ORBIS_PAD_BUTTON_TRIANGLE)))){
   const MediaSegment s=segments[seg_at];segment_done[seg_at]=true;b&=~ORBIS_PAD_BUTTON_TRIANGLE;
   plog(s.outro?"Playback: skipping the credits":"Playback: skipping the intro");
   if(seg_next){skip=PLAY_NEXT;break;}
   target=s.end;player_seek(s.end>base?s.end-base:0);hold_until=now+3000;
   if(seg_mode==SKIP_AUTO){skip_toast=T(s.outro?"Credits skipped":"Intro skipped");skip_toast_until=now+2500;}
  }
  // The bar (PS3 HUD): the first press with it away only shows it, Play /
  // Pause focused -- except Left / Right, which skip 10 s and go on skipping
  // until another button. With it up, Left / Right move the focus across
  // Play / Pause, Volume and Picture, and X uses the focused one: Play
  // pauses, Volume opens its slider (Up / Down, Circle done), Picture opens
  // its panel, which has the buttons to itself until Circle closes it. Music
  // has no bar: Up / Down change the volume, shown for a moment.
  // Picture (PS3 L1): the size, position and shape -- Fit / Fill / Stretch --
  // kept for every video, because they correct for the screen, not the film.
  // Holding Triangle 3 s resets it: held, so a bump cannot undo it.
  // The track menu: Up / Down choose, Left / Right or Triangle switch between
  // audio and subtitles, X plays the choice from here, Circle closes it.
  if(osd.tracks_open){
   const int n=osd.tracks_sub?(int)osd.sub_names.size():(int)osd.audio_names.size();int& sel=osd.tracks_sub?osd.sub_sel:osd.audio_sel;
   if(n&&(b&ORBIS_PAD_BUTTON_UP))sel=(sel+n-1)%n;
   else if(n&&(b&ORBIS_PAD_BUTTON_DOWN))sel=(sel+1)%n;
   else if((b&(ORBIS_PAD_BUTTON_LEFT|ORBIS_PAD_BUTTON_RIGHT|ORBIS_PAD_BUTTON_TRIANGLE))&&!osd.audio_names.empty())osd.tracks_sub=!osd.tracks_sub;
   else if((b&ORBIS_PAD_BUTTON_CROSS)&&offline){
    if(osd.audio_sel!=osd.audio_now&&osd.audio_sel<(int)local_tracks.size()){player_select_audio(local_tracks[osd.audio_sel].id);osd.audio=audio_chip(osd.audio_names[osd.audio_sel]);audio_checked=false;}
    if(osd.sub_sel!=osd.sub_now&&osd.sub_sel<=(int)local_subs.size()){player_select_subtitle(osd.sub_sel?local_subs[osd.sub_sel-1].id:0);osd.subtitles=osd.sub_sel?osd.sub_names[osd.sub_sel]:"";}
    osd.tracks_open=false;}
   else if(b&ORBIS_PAD_BUTTON_CROSS){if(osd.audio_sel!=osd.audio_now||osd.sub_sel!=osd.sub_now){restart=true;break;}osd.tracks_open=false;}
   else if(b&ORBIS_PAD_BUTTON_CIRCLE)osd.tracks_open=false;
   osd_until=now+5000;b=0;
  }
  else if(!audio_only&&!live&&started&&!picture&&!volume_active&&(b&ORBIS_PAD_BUTTON_TRIANGLE)){
   if(!open_tracks()){skip_toast=T("No other tracks");skip_toast_until=now+2000;}
   osd_until=now+5000;b=0;
  }
  if(picture){
   if(b&ORBIS_PAD_BUTTON_CIRCLE){picture=false;save_settings();}
   else{
    if(b&ORBIS_PAD_BUTTON_SQUARE)settings.pic_aspect=pic_aspect_next(settings.pic_aspect);
    // tri_used: this press already reset (or was down when the panel opened).
    bool reset=false;const bool tri=buttons()&ORBIS_PAD_BUTTON_TRIANGLE;
    if(tri&&!tri_down){tri_down=true;tri_used=false;tri_since=now;}
    else if(tri&&!tri_used&&now-tri_since>=3000){reset=true;tri_used=true;}
    else if(!tri)tri_down=false;
    if(reset){settings.pic_aspect=PIC_FIT;settings.pic_w=settings.pic_h=PIC_DEFAULT;settings.pic_x=settings.pic_y=0;}
    if(b&ORBIS_PAD_BUTTON_R1)picture_move=!picture_move;
    const int dx=(b&ORBIS_PAD_BUTTON_RIGHT)?1:(b&ORBIS_PAD_BUTTON_LEFT)?-1:0,dy=(b&ORBIS_PAD_BUTTON_UP)?1:(b&ORBIS_PAD_BUTTON_DOWN)?-1:0;
    if(picture_move){settings.pic_x=pic_shift_clamp(settings.pic_x+dx);settings.pic_y=pic_shift_clamp(settings.pic_y+dy);}
    else{settings.pic_w=pic_clamp(settings.pic_w+dx);settings.pic_h=pic_clamp(settings.pic_h+dy);}
   }
   player_picture(settings.pic_aspect,settings.pic_w,settings.pic_h,settings.pic_x,settings.pic_y);
   b=0;
  }
  else if(volume_active){
   osd_until=now+5000;
   const int step=(b&ORBIS_PAD_BUTTON_UP)?5:(b&ORBIS_PAD_BUTTON_DOWN)?-5:0;
   if(step){settings.volume=std::max(0,std::min(100,settings.volume+step));player_volume(settings.volume);volume_changed=true;}
   else if(b&ORBIS_PAD_BUTTON_CIRCLE)volume_active=false;
   b=0;
  }
  else if(audio_only&&started&&(b&(ORBIS_PAD_BUTTON_UP|ORBIS_PAD_BUTTON_DOWN))){
   settings.volume=std::max(0,std::min(100,settings.volume+((b&ORBIS_PAD_BUTTON_UP)?5:-5)));player_volume(settings.volume);volume_changed=true;volume_until=now+1500;b=0;}
  else if(!audio_only&&started&&b){
   const uint32_t nav=b&(ORBIS_PAD_BUTTON_LEFT|ORBIS_PAD_BUTTON_RIGHT);
   // Live TV cannot be paused, skipped or scrubbed: its bar starts on Volume
   // and has no Play / Pause stop, and X does nothing elsewhere.
   const int first=live?OSD_VOLUME:OSD_PLAY;
   // Live TV: Up / Down are the volume, bar up or not, its slider shown 2 s.
   if(live&&(b&(ORBIS_PAD_BUTTON_UP|ORBIS_PAD_BUTTON_DOWN))){
    settings.volume=std::max(0,std::min(100,settings.volume+((b&ORBIS_PAD_BUTTON_UP)?5:-5)));player_volume(settings.volume);volume_changed=true;
    volume_until=now+2000;control=OSD_VOLUME;b&=~(ORBIS_PAD_BUTTON_UP|ORBIS_PAD_BUTTON_DOWN);
   }
   // Films, shows: the scrub bar is a stop of its own, under the controls
   // row, and where the bar opens. On it Left / Right scrub (below, holding
   // speeds up) and X pauses; Up goes to the controls, Down from them back.
   if(!bar_shown){
    control=live?first:OSD_SCRUB;
    // Left / Right scrub at once; Live TV has nothing to scrub.
    if(live)b&=~nav;
    b&=~(ORBIS_PAD_BUTTON_CROSS|ORBIS_PAD_BUTTON_SQUARE|ORBIS_PAD_BUTTON_UP|ORBIS_PAD_BUTTON_DOWN|ORBIS_PAD_BUTTON_TRIANGLE);
   }
   else if(control==OSD_SCRUB){
    if(b&ORBIS_PAD_BUTTON_UP)control=OSD_PLAY;
    b&=~(ORBIS_PAD_BUTTON_UP|ORBIS_PAD_BUTTON_DOWN);
   }
   else{
    if(!live&&(b&ORBIS_PAD_BUTTON_DOWN))control=OSD_SCRUB;
    if(nav){control=control<0?first:std::max(first,std::min(OSD_CONTROLS-1,control+((nav&ORBIS_PAD_BUTTON_RIGHT)?1:-1)));b&=~nav;}
    if(b&ORBIS_PAD_BUTTON_CROSS){
     if(control==OSD_VOLUME){volume_active=!live;b&=~ORBIS_PAD_BUTTON_CROSS;}
     if(control==OSD_PICTURE||live){picture=true;picture_move=false;tri_down=buttons()&ORBIS_PAD_BUTTON_TRIANGLE;tri_used=true;b&=~ORBIS_PAD_BUTTON_CROSS;}
    }
   }
   osd_until=now+5000;
  }
  if(b&ORBIS_PAD_BUTTON_CIRCLE){cancelled=true;break;}
  // An album: R1 is the next track; L1 restarts this one, or goes back a track
  // in its first few seconds.
  if(audio_only&&osd.tracks>1&&started){
   if((b&ORBIS_PAD_BUTTON_R1)&&osd.track<osd.tracks){skip=PLAY_NEXT;break;}
   if(b&ORBIS_PAD_BUTTON_L1){if(pos>base+3000||osd.track<=1){player_seek(0);target=base;hold_until=now+1500;}else{skip=PLAY_PREVIOUS;break;}}
  }
  // A series: R1 the next episode, L1 the previous one.
  if(series&&started){
   if((b&ORBIS_PAD_BUTTON_R1)&&osd.has_next){skip=PLAY_NEXT;break;}
   if((b&ORBIS_PAD_BUTTON_L1)&&osd.has_prev){skip=PLAY_PREVIOUS;break;}
  }
  if((b&ORBIS_PAD_BUTTON_CROSS)&&!live){paused=!paused;player_pause(paused);osd_until=now+5000;}
  // Music: Square chooses the visualizer (kept for next time); video: it hides the bar.
  if((b&ORBIS_PAD_BUTTON_SQUARE)&&audio_only){settings.viz=(settings.viz+1)%VIZ_COUNT;save_settings();viz_toast_until=now+2000;}
  else if(b&ORBIS_PAD_BUTTON_SQUARE)osd_until=now<osd_until?0:now+5000;
  if(b&(ORBIS_PAD_BUTTON_UP|ORBIS_PAD_BUTTON_DOWN|ORBIS_PAD_BUTTON_TRIANGLE))osd_until=now+5000;
  const uint32_t seek=b&(ORBIS_PAD_BUTTON_LEFT|ORBIS_PAD_BUTTON_RIGHT|ORBIS_PAD_BUTTON_L2|ORBIS_PAD_BUTTON_R2);
  if(seek&&!live&&started){
   const bool first_press=!scrubbing;
   if(!scrubbing){target=shown;scrubbing=true;scrub_presses=0;}
   if((seek&(ORBIS_PAD_BUTTON_L2|ORBIS_PAD_BUTTON_R2))&&!osd.chapters.empty()){
    // Chapters, as a Blu-ray player: R2 the next one's start; L2 this one's
    // start when well into it (3 s), else the one before. Presses in a row go
    // on stepping; the seek happens once they stop, as for a scrub.
    if(seek&ORBIS_PAD_BUTTON_R2){for(const auto& c:osd.chapters)if(c.start>target+500){target=c.start;break;}}
    else{const uint64_t into=first_press?3000:500;uint64_t to=0;for(const auto& c:osd.chapters)if(c.start+into<target)to=c.start;target=to;}
   }else{
    const uint64_t step=(seek&(ORBIS_PAD_BUTTON_L2|ORBIS_PAD_BUTTON_R2))?300000:scrub_presses<6?10000:scrub_presses<16?30000:60000;
    if(seek&(ORBIS_PAD_BUTTON_LEFT|ORBIS_PAD_BUTTON_L2))target=target>step?target-step:0;else target+=step;
   }
   if(item.duration&&target+5000>item.duration)target=item.duration>5000?item.duration-5000:0;
   ++scrub_presses;scrub_at=now;osd_until=now+5000;
  }
  if(scrubbing&&now-scrub_at>700){
   // The transcode starts at the resume point; earlier positions are clamped to it.
   player_seek(target>base?target-base:0);if(target<base)target=base;scrubbing=false;hold_until=now+3000;osd_until=now+3000;
  }
  if(started&&!reported&&!offline){reported=true;report_playback("",item,session,source_id,pos,paused);last_report=time(nullptr);}
  if(!offline&&time(nullptr)-last_report>=10){report_playback("/Progress",item,session,source_id,pos,paused);last_report=time(nullptr);
   // Every 30 s: free memory, so a leak shows before it runs out.
   if(settings.debug_log&&(last_report-began)%30<10)plog(("Playback: "+resource_report()).c_str());}
  if(started&&!paused&&!player_active()&&time(nullptr)-began>2){finished=true;break;}
  // Live TV watchdog. A stream that jumps -- segments expired while it lagged,
  // a provider's stitched ad break -- can leave the picture stopped while the
  // sound goes on (its timestamps went backwards). No new frame for 6 s while
  // playing: reconnect, which starts again at the live edge. Three times a
  // minute at most, so a dead channel cannot loop. When the sound has gone
  // on 2 s past the last frame (a stitched ad break: Pluto's bring their own
  // streams, and the picture's one gets nothing more) it is that, not
  // buffering: reconnect after 2.5 s. (Switching to the ad's video track
  // was tried: it never gave a picture.)
  if(live&&started&&!paused&&!audio_only){const uint64_t last=player_last_frame_ms();
   // Sound still reaching the speakers (MPV's own positions stop with the
   // picture): the newest non-silent audio came after the last frame.
   const uint64_t sound=audio_last_sound_ms();
   const bool sound_on=sound>last+2000&&now<sound+1000;
   // At least 20 s apart, two a minute: each reload costs memory, and three in
   // 50 s ran it out (the app died loading the fourth).
   if(last&&(now>last+6000||(sound_on&&now>last+2500))&&(!reconnect_at||now>reconnect_at+20000)){
    if(now>reconnect_window+60000){reconnect_window=now;reconnects=0;}
    if(reconnects<2){++reconnects;reconnect_at=now;reconnect_us=mono_us();plog(sound_on?"Live TV: picture stopped while the sound went on; reconnecting":"Live TV: picture stalled for 6 s; reconnecting");plog(("Live TV: "+resource_report()).c_str());if(!player_reload(url)){last_error=player_error();play_failed=true;break;}}}}
  if(!started&&time(nullptr)-began>start_limit){last_error=T("Decoder could not start this stream within 45 seconds");break;}
  usleep(1000);
 }
 if(buffering_active())buffering_finish(false);
 if(picture||volume_changed)save_settings();
 uint64_t pos=base+player_time();player_close();trickplay_end();
 if(!offline)finish_playback(item,session,source_id,pos,paused);
 else if(started){download_played(item,pos);if(g_token[0]&&strncmp(item.base.id,"local:",6))finish_playback(item,"","",pos,paused);}
 // A new audio or subtitle track: the same item again from here, with it.
 if(restart){const JFMediaSource& s=track_sources.source[track_source];const JFTracks& t=s.tracks;
  const int new_audio=t.n_audio?t.audio[osd.audio_sel].index:audio,new_sub=osd.sub_sel>0?t.subs[osd.sub_sel-1].index:-1;
  const std::string new_audio_label=t.n_audio?audio_chip(t.audio[osd.audio_sel].label):audio_label,new_sub_label=osd.sub_sel>0?std::string(t.subs[osd.sub_sel-1].label):"";
  plog(("Playback: switching to audio "+std::to_string(new_audio)+", subtitles "+std::to_string(new_sub)).c_str());
  item.resume=pos;play_resume_once=true;wait_release();
  return play(item,new_audio,new_sub,source.empty()?std::string(s.id):source,new_audio_label.empty()?std::string(t.audio[osd.audio_sel].label):new_audio_label,new_sub_label,queue);}
 // A channel's own stream would not play: try it once more through the server.
 if(remote&&!started&&!cancelled){plog(("Live TV: direct stream did not start ("+last_error+"); through the server").c_str());playback_force_server_once();return play(item,audio,subtitle,source,audio_label,subtitle_label,queue);}
 // The original file would not decode: once more as the server's H264/AAC
 // transcode, from here. That is not an original file, so this cannot repeat.
 if(!live&&!offline&&is_static&&!cancelled&&(audio_fallback||play_failed||!started)){
  plog(("Playback: fallback to a server transcode ("+(audio_fallback?std::string("the sound could not be decoded"):last_error)+")").c_str());
  if(started)item.resume=pos;play_resume_once=started||resume_on;last_error.clear();playback_force_transcode_once();wait_release();
  return play(item,audio,subtitle,source,audio_label,subtitle_label,queue);}
 if((!started&&!cancelled)||play_failed)error_screen();wait_release();
 if(play_failed)return PLAY_STOPPED;return skip!=PLAY_STOPPED?skip:finished?PLAY_ENDED:PLAY_STOPPED;}
// Music plays through a queue -- an album, a playlist, the Songs tab from the
// chosen track -- in order or shuffled (Triangle; kept for the next queue).
// R1 / L1 skip, the queue screen (Options) jumps, and when a track ends the
// next starts by itself. Shuffling keeps the playing track and deals the
// rest after it, as the PS3 does.
static bool music_shuffle=false;
static void play_tracks(const std::vector<Item>& list,int at,uint64_t resume=0){
 if(list.empty())return;const int count=(int)list.size();at=std::max(0,std::min(count-1,at));
 static std::minstd_rand dealer((unsigned)mono_us());
 std::vector<int> order;int pos=0;
 auto arrange=[&](int current){order.resize(count);for(int i=0;i<count;++i)order[i]=i;
  if(music_shuffle&&count>1){std::swap(order[0],order[current]);for(int i=count-1;i>1;--i){const int j=1+(int)(dealer()%(unsigned)i);std::swap(order[i],order[j]);}pos=0;}else pos=current;};
 auto fill=[&](PlayQueue& q){q.track=pos+1;q.tracks=count;q.shuffle=music_shuffle;q.names.clear();for(int i:order)q.names.push_back(list[i].base.name);
  q.upcoming.clear();for(int k=pos+1;k<count&&k<=pos+3;++k)q.upcoming.push_back(list[order[k]].base.name);q.up_next=q.upcoming.empty()?"":q.upcoming[0];};
 arrange(at);bool first=true;
 for(;;){
  const int index=order[pos];Item track=list[index];track.resume=first?resume:0;first=false;
  PlayQueue queue;fill(queue);queue.on_shuffle=[&](PlayQueue& q){music_shuffle=q.shuffle;arrange(index);fill(q);};
  const PlayEnd end=play(track,-1,-1,"","","",&queue);
  if(end==PLAY_JUMP&&queue.jump>=0&&queue.jump<count)pos=queue.jump;
  else if(end==PLAY_PREVIOUS)pos=std::max(0,pos-1);
  else if((end==PLAY_NEXT||end==PLAY_ENDED)&&pos+1<count)++pos;
  else break;
 }
}
// A track from its page: the whole album is the queue.
static void play_music(const Item& first){
 Page album;if(first.album_id.empty()||!fetch_album_tracks(first.album_id,album)||album.items.empty())album.items={first};
 int at=-1;for(size_t i=0;i<album.items.size();++i)if(!strcmp(album.items[i].base.id,first.base.id))at=(int)i;
 if(at<0){album.items.insert(album.items.begin(),first);at=0;}
 for(auto& track:album.items){if(track.album.empty())track.album=first.album;if(track.album_id.empty())track.album_id=first.album_id;if(track.artist.empty())track.artist=first.artist;}
 play_tracks(album.items,at,first.resume);
}
// A series plays on: when an episode ends the next starts by itself (from its
// beginning), and R1 / L1 skip. The first keeps the detail page's choices.
static void play_episodes(const Item& first,int audio,int subtitle,const std::string& source,const std::string& audio_label,const std::string& subtitle_label){
 player_subtitle_delay(0);
 Item episode=first;bool chosen=true;
 for(;;){
  Item prev,next;PlayQueue queue;
  if(!fetch_adjacent_episodes(episode,prev,next,queue.has_prev,queue.has_next))plog("Playback: no neighbouring episodes found");
  if(queue.has_next){char code[32]="";if(next.episode)snprintf(code,sizeof code,"S%d:E%d - ",next.season,next.episode);queue.up_next=code+std::string(next.base.name);}
  const PlayEnd end=chosen?play(episode,audio,subtitle,source,audio_label,subtitle_label,&queue):play(episode,-1,-1,"","","",&queue);
  chosen=false;
  if((end==PLAY_NEXT||end==PLAY_ENDED)&&queue.has_next)episode=next;
  else if(end==PLAY_PREVIOUS&&queue.has_prev)episode=prev;
  else break;
  episode.resume=0;
  if(episode.series.empty())episode.series=first.series;if(episode.series_id.empty())episode.series_id=first.series_id;
 }
}
// "English - EAC3 - 5.1 - Default" -> "EAC3 5.1", for the detail page's chip.
static std::string audio_chip(const std::string& label){
 std::vector<std::string> parts;size_t at=0;for(;;){auto next=label.find(" - ",at);parts.push_back(label.substr(at,next==std::string::npos?std::string::npos:next-at));if(next==std::string::npos)break;at=next+3;}
 std::string out;for(size_t i=0;i<parts.size();++i){if((i==0&&parts.size()>1)||parts[i]=="Default"||parts[i]=="Forced"||parts[i]=="External"||parts[i].empty())continue;if(!out.empty())out+=" ";out+=parts[i];}return out;
}
// Returns true with `person` set when a cast card asked for that actor's filmography.
static bool detail_screen(const Item& initial,Person& person){
 UiInputScope input_scope;Item item=initial;notice("Loading item...");const uint64_t asked=mono_ms();if(!fetch_detail(initial,item)){error_screen();return false;}
 plog(("Detail: loaded in "+std::to_string(mono_ms()-asked)+" ms").c_str());
 static JFMediaSources sources;memset(&sources,0,sizeof sources);jellyfin_parse_media_sources(responseBuffer,&sources);request_detail_art(item);
 int source=0,sub_slot=-1;auto default_audio=[&](){auto t=sources.n_sources?&sources.source[source].tracks:nullptr;return t&&t->default_audio>=0&&t->default_audio<t->n_audio?t->default_audio:0;};int audio_slot=default_audio();
 DetailView view;wait_release();
 for(;;){
  auto tracks=sources.n_sources?&sources.source[source].tracks:nullptr;
  view.audio=tracks&&tracks->n_audio?tracks->audio[audio_slot].label:T("Server default");
  view.subtitles=tracks&&sub_slot>=0?tracks->subs[sub_slot].label:T("Off");
  view.version=sources.n_sources?sources.source[source].label:T("Server default");
  view.video=sources.n_sources?sources.source[source].summary:"";
  if(view.video.empty()&&sources.n_sources>1)view.video=sources.source[source].label;
  view.audio_chip=tracks&&tracks->n_audio?audio_chip(view.audio):"";
  const auto actions=detail_actions(item);const int cast=(int)item.people.size();
  draw_detail(item,view);present();auto b=press();
  if(b&ORBIS_PAD_BUTTON_CIRCLE)return false;
  if(b&ORBIS_PAD_BUTTON_UP&&view.row>0){view.row--;view.col=view.row==0?0:std::min(view.col,2);}
  else if(b&ORBIS_PAD_BUTTON_DOWN&&view.row<(cast?2:1)){view.row++;view.col=view.row==2?view.cast_first:std::min(view.col,2);}
  else if(b&(ORBIS_PAD_BUTTON_LEFT|ORBIS_PAD_BUTTON_RIGHT)){
   const int dir=b&ORBIS_PAD_BUTTON_LEFT?-1:1,count=view.row==0?(int)actions.size():view.row==1?3:cast;
   view.col=std::max(0,std::min(count-1,view.col+dir));
   if(view.row==2){if(view.col<view.cast_first)view.cast_first=view.col;if(view.col>=view.cast_first+DETAIL_CAST_VISIBLE)view.cast_first=view.col-DETAIL_CAST_VISIBLE+1;}
  }
  else if(b&ORBIS_PAD_BUTTON_CROSS){
   if(view.row==0){
    const auto action=actions[std::min(view.col,(int)actions.size()-1)];
    if(action==ACT_RESUME||action==ACT_PLAY||action==ACT_START){
     Item target=item;if(action==ACT_START)target.resume=0;
     const std::string audio_name=tracks&&tracks->n_audio?audio_chip(tracks->audio[audio_slot].label):"",sub_name=tracks&&sub_slot>=0?tracks->subs[sub_slot].label:"";
     const int audio_index=tracks&&tracks->n_audio&&audio_slot!=default_audio()?tracks->audio[audio_slot].index:-1,sub_index=tracks&&sub_slot>=0?tracks->subs[sub_slot].index:-1;
     const std::string source_id=sources.n_sources?sources.source[source].id:"",audio_label=audio_name.empty()?view.audio:audio_name;
     if(!strcmp(target.base.type,"Audio"))play_music(target);
     else if(!strcmp(target.base.type,"Episode")&&!target.series_id.empty())play_episodes(target,audio_index,sub_index,source_id,audio_label,sub_name);
     else play(target,audio_index,sub_index,source_id,audio_label,sub_name);
     // Resume point and watched state change with playback.
     Item fresh;if(fetch_detail(item,fresh)){fresh.people=fresh.people.empty()?item.people:fresh.people;item=fresh;request_detail_art(item);}
     view.col=0;wait_release();continue;
    }
    // Download it, or its whole season: queued, the page says Downloaded.
    if(action==ACT_DOWNLOAD||action==ACT_DOWNLOAD_SEASON){Item target=item;
     if(action==ACT_DOWNLOAD_SEASON){target=Item{};snprintf(target.base.id,sizeof target.base.id,"%s",item.season_id.c_str());snprintf(target.base.type,sizeof target.base.type,"%s","Season");snprintf(target.base.name,sizeof target.base.name,"%s",item.base.name);target.series=item.series;}
     if(!download_item(target))error_screen();else home_dirty=true;continue;}
    if(action==ACT_FAVOURITE){if(jf_set_favourite(item.base.id,!item.favourite)){item.favourite=!item.favourite;page_cache_clear();}else{last_error=T("Favourite update failed");error_screen();}}
    if(action==ACT_WATCHED){if(jf_set_played(item.base.id,!item.played)){item.played=!item.played;page_cache_clear();if(item.played)item.resume=0;view.col=std::min(view.col,(int)detail_actions(item).size()-1);}else{last_error=T("Watched update failed");error_screen();}}
   }
   else if(view.row==1){
    if(view.col==0&&sources.n_sources){source=(source+1)%sources.n_sources;audio_slot=default_audio();sub_slot=-1;}
    if(view.col==1&&tracks&&tracks->n_audio)audio_slot=(audio_slot+1)%tracks->n_audio;
    if(view.col==2&&tracks&&tracks->n_subs)sub_slot=(sub_slot+2)%(tracks->n_subs+1)-1;
   }
   else if(view.row==2&&view.col<cast){person=item.people[view.col];return true;}
  }

 }
}
// Downloads: the files saved here (PS3 offline downloads). X plays one from
// its file, Square deletes it, Triangle stops what is downloading.
static void downloads_screen(){
 UiInputScope input_scope;wait_release();int selected=0;
 auto entries=downloads_list();int seen=download_status().finished;
 for(;;){
  const DownloadStatus status=download_status();
  if(status.finished!=seen){seen=status.finished;entries=downloads_list();}
  selected=std::max(0,std::min(selected,(int)entries.size()-1));
  for(int i=std::max(0,selected-8);i<std::min((int)entries.size(),selected+9);++i)load_art(entries[i].item.base.id);
  std::string note=usb_status();if(!note.empty())note=T(note.c_str());else if(settings.download_usb)note=T("New downloads are saved to the USB drive.");
  draw_downloads(entries,selected,status,note);present();const auto b=press();
  if(b&ORBIS_PAD_BUTTON_CIRCLE)return;
  if(b&ORBIS_PAD_BUTTON_UP)selected=std::max(0,selected-1);
  if(b&ORBIS_PAD_BUTTON_DOWN)selected=std::min((int)entries.size()-1,selected+1);
  if((b&ORBIS_PAD_BUTTON_TRIANGLE)&&(status.active||status.queued||status.paused))download_pause(!status.paused);
  if((b&ORBIS_PAD_BUTTON_OPTIONS)&&(status.active||status.queued)&&confirm(T("Stop downloading?"),T("The file downloading now and the ones waiting are removed."),T("Stop"),[&]{draw_downloads(entries,selected,status,note);}))download_cancel();
  if(entries.empty())continue;
  const DownloadEntry entry=entries[selected];
  if(b&ORBIS_PAD_BUTTON_CROSS){play(entry.item,-1,-1,"");entries=downloads_list();wait_release();}
  if((b&ORBIS_PAD_BUTTON_SQUARE)&&confirm(T("Delete this download?"),entry.item.base.name,T("Delete"),[&]{draw_downloads(entries,selected,status,note);})){download_delete(entry);entries=downloads_list();}
 }
}
// USB drives (PS3 Media tab): read by themselves, whatever Save Downloads To
// says. The drives, then their folders; X opens a folder or plays a file, and
// a song plays its folder's music from it (shuffle and the queue as ever).
static void usb_screen(){
 UiInputScope input_scope;wait_release();
 std::vector<std::string> path;std::vector<int> back_to;int selected=0;std::vector<LocalEntry> entries;
 auto load=[&]{entries.clear();
  if(path.empty()){int n=1;for(const auto& drive:usb_drives()){LocalEntry e;e.name=TF("USB drive %d",n++);e.path=drive;e.kind=LOCAL_FOLDER;entries.push_back(e);}}
  else list_local_folder(path.back(),entries);};
 load();
 // One drive in: straight into it.
 const bool one_drive=entries.size()==1;if(one_drive){path.push_back(entries[0].path);back_to.push_back(0);load();}
 plog(("USB: browsing, "+std::to_string(usb_drives().size())+" drive(s)").c_str());
 std::string signature=usb_drives_signature();uint64_t checked=mono_ms();
 for(;;){
  // A drive plugged in or pulled out while the page is open.
  if(mono_ms()-checked>2000){checked=mono_ms();const std::string now=usb_drives_signature();
   if(now!=signature){signature=now;if(!path.empty()&&now.find(path.front()+";")==std::string::npos){path.clear();back_to.clear();selected=0;}load();}}
  std::vector<LocalRow> rows;
  for(const auto& e:entries){LocalRow r;r.name=e.name;r.kind=e.kind;
   if(e.kind==LOCAL_FOLDER)r.detail=path.empty()?e.path:std::string();
   else{char b[32];if(e.bytes>=1000000000ULL)snprintf(b,sizeof b,"%.1f GB",e.bytes/1e9);else snprintf(b,sizeof b,"%.1f MB",e.bytes/1e6);r.detail=b;}
   rows.push_back(r);}
  selected=std::max(0,std::min(selected,(int)rows.size()-1));
  std::string title=T("USB Drive");if(path.size()>1){const auto s=path.back().rfind('/');title=path.back().substr(s+1);}
  draw_local_browser(title,path.empty()?std::string():path.back(),rows,selected,
   path.empty()?T("No USB drive found. Plug one in and it shows here by itself."):T("No videos or music in this folder."));
  present();const auto b=press();
  if(b&ORBIS_PAD_BUTTON_CIRCLE){
   if(path.empty()||(one_drive&&path.size()==1))return;
   path.pop_back();selected=back_to.back();back_to.pop_back();load();continue;}
  if(b&ORBIS_PAD_BUTTON_UP)selected=std::max(0,selected-1);
  if(b&ORBIS_PAD_BUTTON_DOWN)selected=std::min((int)rows.size()-1,selected+1);
  if(b&ORBIS_PAD_BUTTON_L2)selected=std::max(0,selected-9);
  if(b&ORBIS_PAD_BUTTON_R2)selected=std::min((int)rows.size()-1,selected+9);
  if(!(b&ORBIS_PAD_BUTTON_CROSS)||entries.empty())continue;
  const LocalEntry e=entries[selected];
  if(e.kind==LOCAL_FOLDER){path.push_back(e.path);back_to.push_back(selected);selected=0;load();continue;}
  plog(("USB: playing "+e.name).c_str());
  if(e.kind==LOCAL_VIDEO)play(local_item(e),-1,-1,"");
  else{std::vector<Item> list;int at=0;for(const auto& f:entries)if(f.kind==LOCAL_AUDIO){if(f.path==e.path)at=(int)list.size();list.push_back(local_item(f));}play_tracks(list,at);}
  wait_release();
 }
}
// No server needed (sign-in screen, or a server that cannot be reached): the
// USB drive and the downloads, as the PS3's Media tab and Offline library.
static void offline_screen(){
 UiInputScope input_scope;wait_release();int selected=0;
 for(;;){
  std::vector<LocalRow> rows;LocalRow usb;usb.name=T("USB Drive");usb.kind=LOCAL_FOLDER;const auto drives=usb_drives();
  usb.detail=drives.empty()?T("No drive found"):TF("%d drive(s)",(int)drives.size());rows.push_back(usb);
  LocalRow dl;dl.name=T("Downloads");dl.kind=LOCAL_FOLDER;rows.push_back(dl);
  draw_local_browser(T("Without a server"),T("Videos and music on a USB drive, and what you have downloaded."),rows,selected,"");present();
  const auto b=press();
  if(b&ORBIS_PAD_BUTTON_CIRCLE)return;
  if(b&ORBIS_PAD_BUTTON_UP)selected=0;
  if(b&ORBIS_PAD_BUTTON_DOWN)selected=1;
  if(b&ORBIS_PAD_BUTTON_CROSS){if(selected==0)usb_screen();else downloads_screen();wait_release();}
 }
}
struct Location {std::string parent,title,query;int mode=0,start=0,selected=0,first=0;std::string breadcrumb{};std::string letter{};bool letters=false;};
// An album lists its tracks; an artist or genre its albums; a playlist its items in order.
static int child_mode(const char* t){return !strcmp(t,"MusicAlbum")?MODE_ALBUM:!strcmp(t,"MusicArtist")?MODE_ARTIST:!strcmp(t,"MusicGenre")?MODE_GENRE:!strcmp(t,"Playlist")?MODE_PLAYLIST:0;}
static Location child_location(const Location& current,const Item& item,bool home){
 Location next{item.base.id,home?item.base.name:current.title,"",child_mode(item.base.type),0,0};
 if(!home){std::string parent=current.breadcrumb;if(!strcmp(item.base.type,"Series"))next.breadcrumb=std::string(item.base.name)+" / Seasons";
 else if(!strcmp(item.base.type,"Season")){const std::string suffix=" / Seasons";if(parent.size()>=suffix.size()&&parent.compare(parent.size()-suffix.size(),suffix.size(),suffix)==0)parent.resize(parent.size()-suffix.size());next.breadcrumb=parent+" / "+item.base.name+" / Episodes";}
 else next.breadcrumb=(parent.empty()?"":parent+" / ")+item.base.name;}
 return next;
}
static uint64_t peek_time(){return mono_us();}
template<class Background> static bool quick_peek_screen(const Item& initial,const PeekOrigin& origin,Background background){
 UiInputScope input_scope;peek_anim animation{};peek_open(&animation,peek_time());
 Item item=initial;load_art(item.base.id);facts_request(item);
 // The page underneath does not change while the peek is up: draw it once.
 background();std::vector<uint32_t> under(framebuffer(),framebuffer()+WIDTH*HEIGHT);
 // Use already fetched library facts and cached artwork: opening never waits
 // for a detail request. Input stays with the peek until it has closed.
 while(peek_tick(&animation,peek_time())!=PEEK_OFF){
  std::string status;facts_copy(item.base.id,item,status);draw_quick_peek(item,origin,peek_progress(&animation,peek_time()),status,under.data());present();auto b=press();
  if(animation.phase==PEEK_CLOSING)continue;
  if(b&(ORBIS_PAD_BUTTON_TRIANGLE|ORBIS_PAD_BUTTON_CIRCLE|ORBIS_PAD_BUTTON_UP|ORBIS_PAD_BUTTON_DOWN|ORBIS_PAD_BUTTON_LEFT|ORBIS_PAD_BUTTON_RIGHT|ORBIS_PAD_BUTTON_L1|ORBIS_PAD_BUTTON_R1)){peek_close(&animation,peek_time());continue;}
  if(b&ORBIS_PAD_BUTTON_CROSS)return true;
  usleep(1000);
 }
 return false;
}
// Search (PS3 Classic search): the field, the keyboard under it while typing,
// and the list -- Down from the keyboard's last row folds it away.
// The search runs on a worker once typing pauses (450 ms after a letter),
// never for a single character, and an answer for a term no longer typed is
// dropped. L2 / R2 narrow the answer to one kind without asking again. The
// term is kept between visits. `open` shows a result and says whether it
// navigated away (a library page), which leaves Search.
// Returns the tab to go to (0 Home, 2 Settings), or -1 to go back.
struct SearchJob{std::string term;Page page;bool ok=false,threaded=false;std::atomic<bool> done{false};pthread_t thread{};};
static void* search_worker(void* p){background_priority();auto job=(SearchJob*)p;job->ok=search_library(job->term,job->page);job->done=true;return nullptr;}
static std::string search_term;
static int search_screen(const std::function<bool(const Item&)>& open){
 UiInputScope input_scope;KeyboardEditor editor(search_term);editor.cursor=editor.input.size();
 SearchView view;view.editor=&editor;view.recents=recent_searches();
 Page answer;std::string shown;std::unique_ptr<SearchJob> job;uint64_t typed_at=0;bool dirty=!search_term.empty();
 auto trimmed=[&]{const auto a=editor.input.find_first_not_of(' ');return a==std::string::npos?std::string():editor.input.substr(a,editor.input.find_last_not_of(' ')-a+1);};
 auto list_size=[&]{return !view.results.empty()?(int)view.results.size():editor.input.empty()?(int)view.recents.size():0;};
 auto filter=[&]{view.results.clear();const std::string want=view.filters.empty()?"":view.filters[view.filter];
  for(const auto& item:answer.items)if(view.filter==0||want==search_kind(item))view.results.push_back(item);
  view.total=view.filter==0?std::max(answer.total,(int)answer.items.size()):(int)view.results.size();view.selected=std::min(view.selected,std::max(0,(int)view.results.size()-1));};
 auto take=[&](const Page& page,const std::string& term,bool ok){answer=page;shown=term;view.failed=!ok;view.filters={"All"};
  for(const auto& item:answer.items){const std::string kind=search_kind(item);if(std::find(view.filters.begin(),view.filters.end(),kind)==view.filters.end())view.filters.push_back(kind);}
  view.filter_counts.assign(view.filters.size(),0);view.filter_counts[0]=std::max(answer.total,(int)answer.items.size());
  for(const auto& item:answer.items)for(size_t f=1;f<view.filters.size();++f)if(view.filters[f]==search_kind(item))++view.filter_counts[f];
  view.filter=0;view.selected=0;filter();plog(("Search: "+std::to_string(answer.items.size())+" results").c_str());};
 auto finish_job=[&]{if(job&&job->threaded)pthread_join(job->thread,nullptr);job.reset();};
 auto leave=[&](int tab){finish_job();search_term=editor.input;wait_release();return tab;};
 auto edited=[&]{typed_at=mono_ms();dirty=true;};
 uint32_t previous=buttons();uint64_t repeat_at=0;
 for(;;){
  const std::string term=trimmed();
  // Typing has paused: search for the term (one letter means nothing yet).
  if(dirty&&!job&&mono_ms()-typed_at>=450){dirty=false;
   if(term.size()<2){answer={};shown.clear();view.results.clear();view.filters.clear();view.failed=false;view.selected=0;}
   else if(term!=shown){job.reset(new SearchJob);job->term=term;job->threaded=pthread_create(&job->thread,nullptr,search_worker,job.get())==0;if(!job->threaded)search_worker(job.get());}}
  if(job&&job->done){const bool current=job->term==trimmed();if(current)take(job->page,job->term,job->ok);finish_job();if(!current)dirty=true;}
  view.searching=job!=nullptr||(dirty&&term.size()>=2&&term!=shown);
  if(view.keys==false&&list_size()==0)view.keys=true;
  for(int i=0;i<(int)view.results.size()&&i<view.selected+10;++i)if(i>=view.selected-10)load_art(view.results[i].base.id);
  draw_search_page(view);present();
  const uint32_t current=buttons();uint32_t b=current&~previous;
  constexpr uint32_t repeat_mask=ORBIS_PAD_BUTTON_UP|ORBIS_PAD_BUTTON_DOWN|ORBIS_PAD_BUTTON_LEFT|ORBIS_PAD_BUTTON_RIGHT|ORBIS_PAD_BUTTON_SQUARE|ORBIS_PAD_BUTTON_L2|ORBIS_PAD_BUTTON_R2;
  const uint64_t now=mono_ms();if(current!=previous)repeat_at=now+350;else if((current&repeat_mask)&&now>=repeat_at){b|=current&repeat_mask;repeat_at=now+85;}
  previous=current;
  if(b&ORBIS_PAD_BUTTON_TOUCH_PAD)return leave(0);
  // L1 / R1 change tab, as on every other screen: Home and Settings.
  if(b&(ORBIS_PAD_BUTTON_L1|ORBIS_PAD_BUTTON_R1))return leave((b&ORBIS_PAD_BUTTON_L1)?0:2);
  if(view.keys){
   const std::string before=editor.input;
   if(b&ORBIS_PAD_BUTTON_CIRCLE){if(editor.input.empty())return leave(-1);editor.input.clear();editor.cursor=0;}
   if(b&ORBIS_PAD_BUTTON_OPTIONS&&list_size()){view.keys=false;continue;}
   // Down from the keyboard's last row folds it away onto the list (PS3).
   if((b&ORBIS_PAD_BUTTON_DOWN)&&list_size()&&editor.row>=(int)editor.layout().size()-1){view.keys=false;view.selected=0;continue;}
   if(b&ORBIS_PAD_BUTTON_UP)editor.move(0,-1);
   if(b&ORBIS_PAD_BUTTON_DOWN)editor.move(0,1);
   if(b&ORBIS_PAD_BUTTON_LEFT)editor.move(-1,0);
   if(b&ORBIS_PAD_BUTTON_RIGHT)editor.move(1,0);
   // L2 / R2 move the text cursor (letters / symbols: the Symbols key).
   if(b&ORBIS_PAD_BUTTON_L2)editor.move_cursor(-1);
   if(b&ORBIS_PAD_BUTTON_R2)editor.move_cursor(1);
   if(b&ORBIS_PAD_BUTTON_SQUARE)editor.backspace();
   if(b&ORBIS_PAD_BUTTON_TRIANGLE)editor.caps=!editor.caps;
   // Done (the wide key) goes to the results, as Options does.
   if((b&ORBIS_PAD_BUTTON_CROSS)&&editor.activate()&&list_size())view.keys=false;
   if(editor.input!=before)edited();
   usleep(1000);continue;
  }
  // The list: results, or the recent searches before anything is typed.
  const int n=list_size();
  if((b&(ORBIS_PAD_BUTTON_CIRCLE|ORBIS_PAD_BUTTON_OPTIONS))||((b&ORBIS_PAD_BUTTON_UP)&&view.selected==0)){view.keys=true;continue;}
  if(b&ORBIS_PAD_BUTTON_UP)view.selected=std::max(0,view.selected-1);
  if(b&ORBIS_PAD_BUTTON_DOWN)view.selected=std::min(n-1,view.selected+1);
  if((b&(ORBIS_PAD_BUTTON_L2|ORBIS_PAD_BUTTON_R2))&&view.filters.size()>1){const int k=(int)view.filters.size();view.filter=(view.filter+((b&ORBIS_PAD_BUTTON_R2)?1:k-1))%k;view.selected=0;filter();}
  if(view.results.empty()){
   // A recent search: search for it again now.
   if((b&ORBIS_PAD_BUTTON_CROSS)&&n){editor.input=view.recents[view.selected];editor.cursor=editor.input.size();typed_at=0;dirty=true;view.selected=0;}
   if((b&ORBIS_PAD_BUTTON_SQUARE)&&n){forget_search(view.recents[view.selected]);view.recents=recent_searches();view.selected=std::min(view.selected,std::max(0,(int)view.recents.size()-1));}
   usleep(1000);continue;}
  bool go=b&ORBIS_PAD_BUTTON_CROSS;const Item item=view.results[view.selected];
  if(b&ORBIS_PAD_BUTTON_TRIANGLE){const SearchView under=view;go=quick_peek_screen(item,search_row_rect(under,under.selected),[&]{draw_search_page(under);});previous=buttons();}
  if(go){remember_search(shown);view.recents=recent_searches();search_term=editor.input;
   if(open(item))return leave(-1);
   previous=buttons();}
  usleep(1000);
 }
}
// Classic Home rows, in the PS3 order: My Media, Continue Watching, Next Up,
// then Latest for the first movie, show and music library.
// One Home row's request, run on its own thread.
struct RowJob{HomeRowKind kind;Item library;std::string title;HomeShape shape;Page page{};bool ok=false,threaded=false;pthread_t thread{};
 RowJob(HomeRowKind k,const Item& l,const std::string& t,HomeShape s):kind(k),library(l),title(t),shape(s){}};
static void* row_worker(void* p){background_priority();auto job=(RowJob*)p;job->ok=fetch_home_row(job->kind,job->library,job->page);return nullptr;}
static void row_start(RowJob& job){job.threaded=pthread_create(&job.thread,nullptr,row_worker,&job)==0;if(!job.threaded)row_worker(&job);}
static void row_join(RowJob& job){if(job.threaded)pthread_join(job.thread,nullptr);job.threaded=false;}
static bool load_home(HomeView& home,bool quiet=false){
 if(!quiet)notice("Loading Home...");
 // The rows are separate requests: they run side by side rather than one
 // after another. Continue Watching and Next Up need nothing from the
 // library list, so they start before it.
 std::list<RowJob> jobs;
 jobs.emplace_back(HOME_CONTINUE,Item{},T("Continue Watching"),SHAPE_WIDE);row_start(jobs.back());
 jobs.emplace_back(HOME_NEXTUP,Item{},T("Next Up"),SHAPE_WIDE);row_start(jobs.back());
 if(settings.home_onnow){jobs.emplace_back(HOME_ONNOW,Item{},T("On Now"),SHAPE_SQUARE);row_start(jobs.back());}
 Page views;if(!fetch_page("",0,"",0,views)){for(auto& job:jobs)row_join(job);
  if(g_auth_expired||(usb_drives().empty()&&downloads_list().empty()))return false;
  plog("Home: the server cannot be reached; showing the USB drive and downloads");views={};}
 order_libraries(views.items);
 // A USB drive with something on it: its own card, as the PS3's Media tab.
 if(!usb_drives().empty()){Item u;snprintf(u.base.id,sizeof u.base.id,"%s","nav:usb");snprintf(u.base.name,sizeof u.base.name,"%s",T("USB Drive"));snprintf(u.base.type,sizeof u.base.type,"%s","Navigation");u.overview=T("Videos and music on your USB drive, played without the server.");views.items.push_back(u);}
 if(download_status().active||!downloads_list().empty()){Item d;snprintf(d.base.id,sizeof d.base.id,"%s","nav:downloads");snprintf(d.base.name,sizeof d.base.name,"%s",T("Downloads"));snprintf(d.base.type,sizeof d.base.type,"%s","Navigation");d.overview=T("Films and episodes saved to this console or a USB drive.");views.items.push_back(d);}
 bool movies=false,shows=false,music=false;
 for(const auto& library:views.items){
  bool want=(library.collection=="movies"&&!movies)||(library.collection=="tvshows"&&!shows)||(library.collection=="music"&&!music);if(!want)continue;
  movies|=library.collection=="movies";shows|=library.collection=="tvshows";music|=library.collection=="music";
  jobs.emplace_back(HOME_LATEST,library,TF("Latest %s",library.base.name),library.collection=="music"?SHAPE_SQUARE:SHAPE_POSTER);row_start(jobs.back());
 }
 HomeView next;next.focus=home.focus;next.header=home.header;
 auto add=[&](const std::string& title,HomeShape shape,Page& page){if(page.items.empty())return;HomeRow row;row.title=title;row.shape=shape;row.page=page;for(const auto& old:home.rows)if(old.title==title)row.col=old.col;next.rows.push_back(row);};
 add(T("My Media"),SHAPE_LIBRARY,views);
 for(auto& job:jobs){row_join(job);if(job.ok)add(job.title,job.shape,job.page);}
 // The screensaver's slides, as on the PS3: Continue Watching, Next Up, then Latest.
 std::vector<SaverItem> saver;for(const auto& r:next.rows)if(r.shape!=SHAPE_LIBRARY)for(size_t c=0;c<r.page.items.size()&&c<4;++c)if(strcmp(r.page.items[c].base.type,"TvChannel"))saver.push_back({r.page.items[c],r.title});screensaver_set_items(saver);
 next.loaded=true;next.focus=std::min(next.focus,(int)next.rows.size()-1);if(next.rows.empty())next.focus=-1;
 home=next;home_step(home,true);return true;
}
static Location library_location(const Item& library){
 if(library.collection=="livetv")return {"",library.base.name,"",3,0,0};
 const int mode=library.collection=="movies"?MODE_MOVIES:library.collection=="tvshows"?MODE_SHOWS:library.collection=="music"?MODE_MUSIC:0;
 Location next{library.base.id,library.base.name,"",mode,0,0};next.letters=library.collection!="playlists";return next;
}
int main(){if(!platform_init()){platform_shutdown();platform_exit(1);}plog("Jellyfin [PS] PS4 build " JF_BUILD_VERSION " (MPV/FFmpeg)");downloads_startup();theme_load_setting();language_apply();boot_begin();boot_pump();if(http_init()<0){boot_leave();last_error=T("PS4 networking initialization failed. See app.log.");error_screen();app_shutdown();http_end();platform_shutdown();platform_exit(2);}bool authenticated=load_session();boot_pump();update_check_start(8000);std::vector<Location> stack;stack.push_back({"","Home","",0,0,0});Page page;bool reload=true;int header_focus=-1,pending_tab=-1;
 HomeView home;int home_generation=-1;JumpBar jump;
 bool update_offered=false;
 std::vector<uint32_t> boot_still;
 // Open whatever a card holds: a navigation view, a folder or the detail page.
 auto open_item=[&](const Item& item,bool from_home){
  // Live TV is a page of its own, as on the PS3.
  if(!strcmp(item.base.id,"nav:live")||item.collection=="livetv"){
   int next=livetv_screen([&](const Item& channel,const Item* prev,const Item* next){
    // L1 / R1 change to the channel before / after it in the list.
    PlayQueue queue;queue.has_prev=prev;queue.has_next=next;if(next)queue.up_next=next->base.name;
    const PlayEnd end=play(channel,-1,-1,"","","",&queue);
    return end==PLAY_NEXT?1:end==PLAY_PREVIOUS?-1:0;});
   if(next==-2)error_screen();else if(next>=0)pending_tab=next;
   reload=true;ui_input_sync();return;
  }
  if(!strcmp(item.base.id,"nav:usb")){usb_screen();reload=true;ui_input_sync();return;}
  if(!strcmp(item.base.id,"nav:downloads")){downloads_screen();reload=true;home_dirty=true;ui_input_sync();return;}
  // A channel (Home's On Now): straight to the player.
  if(!strcmp(item.base.type,"TvChannel")){play(item,-1,-1,"");reload=true;ui_input_sync();return;}
  if(!strncmp(item.base.id,"nav:",4)){int mode=!strcmp(item.base.id,"nav:live")?3:!strcmp(item.base.id,"nav:continue")?1:2;stack.push_back({"",item.base.name,"",mode,0,0});reload=true;ui_input_sync();return;}
  if(!strcmp(item.base.type,"CollectionFolder")||!strcmp(item.base.type,"UserView")){stack.push_back(library_location(item));reload=true;ui_input_sync();return;}
  if(is_container(item.base.type)||child_mode(item.base.type)){stack.push_back(child_location(stack.back(),item,from_home));reload=true;ui_input_sync();return;}
  // A track: its album is the queue.
  if(!strcmp(item.base.type,"Audio")){play_music(item);reload=true;ui_input_sync();return;}
  Person person;if(detail_screen(item,person)){Location next{person.id,person.name,"",4,0,0};next.breadcrumb=T("Filmography");stack.push_back(next);}
  reload=true;ui_input_sync();
 };
 while(running){if(!authenticated||!g_token[0]||g_auth_expired){boot_leave();facts_stop();art_stop();page_cache_stop();authenticated=sign_in(offline_screen);if(!authenticated)break;stack.resize(1);reload=true;home_generation=-1;}
  // The Live TV guide: loaded once signed in, updated in the background when due.
  {static bool guide_started=false;if(!guide_started){guide_started=true;guide_start();downloads_resume_queue();}}
  if(pending_tab>=0){
  int tab=pending_tab;pending_tab=-1;plog((std::string("Navigation: tab=")+(tab==0?"Home":tab==1?"Search":"Settings")).c_str());
  if(tab==0){stack.resize(1);header_focus=-1;reload=true;}
  else if(tab==1){const int next=search_screen([&](const Item& item){const size_t before=stack.size();open_item(item,false);return stack.size()!=before||pending_tab>=0;});if(next>=0)pending_tab=next;header_focus=-1;reload=true;}
  else{int next=settings_screen();if(next>=0)pending_tab=next;header_focus=-1;reload=true;}
  ui_input_sync();continue;
 }
 const bool at_home=stack.size()==1;
 if(at_home){
  // A USB drive plugged in or pulled out: My Media's USB Drive card follows.
  {static std::string usb_seen=usb_drives_signature();static uint64_t usb_at=0;
   if(!boot_active()&&mono_ms()-usb_at>2000){usb_at=mono_ms();const std::string now=usb_drives_signature();
    if(now!=usb_seen){usb_seen=now;home_dirty=true;reload=true;plog(now.empty()?"USB: drive removed":("USB: drives "+now).c_str());}}}
  // Rows are kept while browsing; Continue Watching and Next Up change with playback.
  if(reload&&(home_generation!=play_generation||!home.loaded||home_dirty)){home_dirty=false;
   // On a cold start the rows load behind the boot animation.
   // On a cold start the artwork on screen is fetched and sized here too, while
   // the mark breathes, so the handoff draws nothing new.
   bool ok=false;if(boot_active())boot_run([&]{ok=load_home(home,true);if(ok)home_prepare_art(home,1500);});else ok=load_home(home);
   if(ok)home_generation=play_generation;else{boot_leave();if(g_auth_expired)continue;error_screen();home.loaded=true;}
  }
  reload=false;jump={};
  // A newer version found by the startup check: offer it once, over Home.
  if(!update_offered&&!boot_active()&&update_state()==UPD_AVAILABLE){update_offered=true;update_screen([&]{draw_home(home,home.focus<0?home.header:-1);});ui_input_sync();}
  home_step(home,false);if(!boot_active())home_request_art(home);
  const int focused_tab=home.focus<0?home.header:-1;boot_tick();
  if(boot_active()){
   // Home's first full drawing is the slow one (every font size and card for
   // the first time: 133 ms on the console). It is made here, on the last frame
   // the mark still has the screen to itself, where a pause shows nothing; the
   // overlay then covers it. The handoff copies that still -- artwork arriving
   // meanwhile waits for the end -- and redraws just the header, where the
   // wordmark is unfolding.
   if(boot_still.empty()){draw_home(home,focused_tab);boot_still.assign(framebuffer(),framebuffer()+WIDTH*HEIGHT);}
   else if(!boot_covers_home()){memcpy(framebuffer(),boot_still.data(),boot_still.size()*4);draw_home_header(focused_tab);}
  }
  else{if(!boot_still.empty()){boot_still.clear();boot_still.shrink_to_fit();}draw_home(home,focused_tab);}
  boot_overlay();present();boot_ready();
  auto b=press();
  // During the handoff any press skips to the end rather than acting on Home.
  if(boot_active()){if(b)boot_skip();usleep(1000);continue;}if(b){char trace[128];snprintf(trace,sizeof trace,"Controls: events=0x%06x home_row=%d header=%d",b,home.focus,focused_tab);plog(trace);}
  const int rows=(int)home.rows.size();
  if(b&ORBIS_PAD_BUTTON_TOUCH_PAD){home.loaded=false;page_cache_clear();reload=true;ui_input_sync();continue;}
  if(b&(ORBIS_PAD_BUTTON_L1|ORBIS_PAD_BUTTON_R1)){pending_tab=(b&ORBIS_PAD_BUTTON_L1)?2:1;ui_input_sync();continue;}
  if(b&ORBIS_PAD_BUTTON_OPTIONS){pending_tab=2;ui_input_sync();continue;}
  if(b&ORBIS_PAD_BUTTON_SQUARE){stack.push_back({"",T("Favourites"),"",2,0,0});reload=true;ui_input_sync();continue;}
  if(b&ORBIS_PAD_BUTTON_UP){if(home.focus>0)home.focus--;else if(home.focus==0){home.focus=-1;home.header=1;}}
  else if(b&ORBIS_PAD_BUTTON_DOWN){if(home.focus<rows-1)home.focus++;}
  else if(home.focus<0){
   if(b&ORBIS_PAD_BUTTON_LEFT&&home.header>0)home.header--;
   else if(b&ORBIS_PAD_BUTTON_RIGHT&&home.header<2)home.header++;
   else if(b&ORBIS_PAD_BUTTON_CROSS){if(home.header==0){if(rows)home.focus=0;}else{pending_tab=home.header;ui_input_sync();}}
   else if(b&ORBIS_PAD_BUTTON_CIRCLE&&rows)home.focus=0;
  }
  else if(home.focus<rows){
   auto& row=home.rows[home.focus];const int n=(int)row.page.items.size();
   if(b&ORBIS_PAD_BUTTON_LEFT&&row.col>0)row.col--;
   else if(b&ORBIS_PAD_BUTTON_RIGHT&&row.col<n-1)row.col++;
   else if(b&ORBIS_PAD_BUTTON_CROSS&&n){open_item(row.page.items[row.col],true);continue;}
   else if(b&ORBIS_PAD_BUTTON_TRIANGLE&&n&&row.shape!=SHAPE_LIBRARY){
    const Item item=row.page.items[row.col];const auto origin=home_focus_rect(home);
    if(quick_peek_screen(item,origin,[&]{draw_home(home,-1);}))open_item(item,true);
    continue;
   }
  }
  // present() already waits for the display: no extra sleep, or Home runs at half rate.
  continue;
 }
 auto& loc=stack.back();if(reload){if(!page_ready(loc.parent,loc.start,loc.query,loc.mode,loc.letter))notice(TF("Loading %s...",loc.title.c_str()));if(!fetch_page(loc.parent,loc.start,loc.query,loc.mode,page,loc.letter)){error_screen();page={};}
  else{if(loc.start+60<page.total)prefetch_page(loc.parent,loc.start+60,loc.query,loc.mode,loc.letter);if(loc.start>=60)prefetch_page(loc.parent,loc.start-60,loc.query,loc.mode,loc.letter);}
  loc.selected=std::min(loc.selected,std::max(0,(int)page.items.size()-1));reload=false;wait_release();}
 jump.show=loc.letters;jump.filter=loc.letter;if(!jump.show)jump.active=false;
 auto grid=library_grid(page,false);int columns=grid.cols;loc.first=library_window(grid,loc.selected,loc.first);int first=loc.first;
 for(int k=first;k<std::min(first+columns*grid.rows,(int)page.items.size());++k)load_art(page.items[k].base.id);
 draw_library(page,loc.title,loc.start,loc.selected,false,header_focus,first,loc.breadcrumb,&jump,music_tab_of(loc.mode));
 present();auto b=press();int count=(int)page.items.size();if(b){char trace[128];snprintf(trace,sizeof trace,"Controls: events=0x%06x selected=%d mode=%d header=%d",b,loc.selected,loc.mode,header_focus);plog(trace);}
 // Route one action per input sample. Never keep a reference into stack after
 // pushing/popping a screen, and never stack the current shortcut view again.
 if(jump.active){
  // PS3 jump bar: Up/Down pick a letter, X lists names starting with it.
  if(b&ORBIS_PAD_BUTTON_UP)jump.sel=(jump.sel+JUMP_ENTRIES-1)%JUMP_ENTRIES;
  else if(b&ORBIS_PAD_BUTTON_DOWN)jump.sel=(jump.sel+1)%JUMP_ENTRIES;
  else if(b&(ORBIS_PAD_BUTTON_RIGHT|ORBIS_PAD_BUTTON_CIRCLE)){jump.active=false;ui_input_sync();}
  else if(b&ORBIS_PAD_BUTTON_CROSS){loc.letter=jump_letter(jump.sel);loc.start=loc.selected=loc.first=0;jump.active=false;reload=true;ui_input_sync();continue;}
  continue;
 }
 if(b&ORBIS_PAD_BUTTON_TOUCH_PAD){stack.resize(1);header_focus=-1;reload=true;ui_input_sync();continue;}
 // A music library's tabs (PS3 sub-tabs): L2 / R2. The library stays the parent.
 if((b&(ORBIS_PAD_BUTTON_L2|ORBIS_PAD_BUTTON_R2))&&music_tab_of(loc.mode)>=0){
  loc.mode=music_tab_mode(music_tab_of(loc.mode)+((b&ORBIS_PAD_BUTTON_R2)?1:-1));loc.start=loc.selected=loc.first=0;loc.letter.clear();header_focus=-1;reload=true;
  plog((std::string("Navigation: music tab ")+music_tab_name(music_tab_of(loc.mode))).c_str());ui_input_sync();continue;}
 if(b&(ORBIS_PAD_BUTTON_L1|ORBIS_PAD_BUTTON_R1)){int current=loc.query.empty()?0:1;pending_tab=(current+((b&ORBIS_PAD_BUTTON_L1)?2:1))%3;header_focus=-1;ui_input_sync();continue;}
 if((b&ORBIS_PAD_BUTTON_OPTIONS)&&header_focus<0&&count&&downloadable(page.items[loc.selected].base.type)){
  const Item item=page.items[loc.selected];const Location view=loc;const Page shown=page;
  if(confirm(T("Download this?"),item.base.name,T("Download"),[&]{draw_library(shown,view.title,view.start,view.selected,false,-1,view.first,view.breadcrumb,&jump,music_tab_of(view.mode));})){if(!download_item(item))error_screen();else home_dirty=true;}
  ui_input_sync();continue;}
 if((b&ORBIS_PAD_BUTTON_OPTIONS)||(header_focus==2&&(b&ORBIS_PAD_BUTTON_CROSS))){pending_tab=2;ui_input_sync();continue;}
 if(header_focus==1&&(b&ORBIS_PAD_BUTTON_CROSS)){pending_tab=1;ui_input_sync();continue;}
 if((b&ORBIS_PAD_BUTTON_TRIANGLE)&&header_focus<0&&count){
  const Item item=page.items[loc.selected];const Location view=loc;const Page shown=page;
  if(quick_peek_screen(item,library_focus_rect(grid,view.selected,view.first,false),[&]{draw_library(shown,view.title,view.start,view.selected,false,-1,view.first,view.breadcrumb,&jump,music_tab_of(view.mode));}))open_item(item,false);
  continue;
 }
 if(header_focus==0&&(b&ORBIS_PAD_BUTTON_CROSS)){stack.resize(1);header_focus=-1;reload=true;ui_input_sync();continue;}
 if(b&ORBIS_PAD_BUTTON_CIRCLE){if(header_focus>=0){header_focus=-1;}else if(!loc.letter.empty()){loc.letter.clear();loc.start=loc.selected=loc.first=0;reload=true;}else{stack.pop_back();reload=true;}ui_input_sync();continue;}
 if(b&ORBIS_PAD_BUTTON_SQUARE){
  if(loc.mode!=2||!loc.parent.empty()){stack.push_back({"",T("Favourites"),"",2,0,0});reload=true;}
  header_focus=-1;ui_input_sync();continue;
 }
 if(header_focus>=0){
  if(b&ORBIS_PAD_BUTTON_LEFT)header_focus=(header_focus+2)%3;
  else if(b&ORBIS_PAD_BUTTON_RIGHT)header_focus=(header_focus+1)%3;
  else if(b&ORBIS_PAD_BUTTON_DOWN)header_focus=-1;
  continue;
 }
 if(b&ORBIS_PAD_BUTTON_UP){if(loc.selected<columns){if(loc.start>=60){loc.start-=60;loc.selected=std::min(59,(59/columns)*columns+loc.selected%columns);loc.first=0;reload=true;}else header_focus=0;}else loc.selected-=columns;}
 else if(b&ORBIS_PAD_BUTTON_DOWN){if(loc.selected+columns<count)loc.selected+=columns;else if((loc.selected/columns+1)*columns<count)loc.selected=count-1;else if(loc.start+60<page.total){loc.start+=60;loc.selected%=columns;loc.first=0;reload=true;}}
 else if(b&ORBIS_PAD_BUTTON_LEFT){
  // Left at the first column opens the letter rail on library roots (PS3).
  if(jump.show&&(loc.selected%columns==0||!count)){jump.active=true;jump.sel=!loc.letter.empty()?jump_entry(loc.letter=="#"?"":loc.letter):count?jump_entry(page.items[loc.selected].base.name):1;ui_input_sync();}
  else if(loc.selected==0&&loc.start>=60){loc.start-=60;loc.selected=59;reload=true;}else loc.selected=std::max(0,loc.selected-1);}
 else if(b&ORBIS_PAD_BUTTON_RIGHT){if(loc.selected==count-1&&loc.start+60<page.total){loc.start+=60;loc.selected=0;reload=true;}else loc.selected=std::min(std::max(0,count-1),loc.selected+1);}
 // A track in a list of tracks (Songs, a playlist) plays that list on from it;
 // in an album, the whole album.
 else if((b&ORBIS_PAD_BUTTON_CROSS)&&count&&!strcmp(page.items[loc.selected].base.type,"Audio")&&loc.mode!=MODE_ALBUM){play_tracks(page.items,loc.selected);reload=true;ui_input_sync();continue;}
 else if((b&ORBIS_PAD_BUTTON_CROSS)&&count){open_item(page.items[loc.selected],false);continue;}
 }boot_leave();livetv_stop();player_close();downloads_stop();facts_stop();art_stop();update_shutdown();app_shutdown();http_end();platform_shutdown();platform_exit(0);}

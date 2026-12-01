// JellyFin [PS] for PS4 - Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// GPL-3.0-or-later, with the attribution terms in NOTICE.
#include "app.h"
#include "thread_priority.h"
#include "auth.h"
#include "playback_model.h"
#include "api_userdata.h"
#include "json_unescape.h"
#include "guide.h"
#include "language.h"
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <atomic>
#include <algorithm>
#include <map>
#include "subtitles.h"
#include "session_crypt.h"
#include <set>
#include <deque>
#include <functional>
#include <vector>
static std::string live_stream_id;
static bool last_static=false,last_remote=false,force_server=false,force_transcode=false;
static int last_audio_track=0,last_sub_track=0;
static std::string last_sub_url;
static std::string last_method,last_reasons;
std::string playback_method(){return last_method;}
std::string playback_reasons(){return last_reasons;}
// "ContainerNotSupported,AudioCodecNotSupported" -> "Container Not Supported, Audio Codec Not Supported".
static std::string readable_reasons(const std::string& raw){
 std::string out;for(size_t i=0;i<raw.size();++i){const char c=raw[i];
  if(c==','){out+=", ";continue;}
  if(i&&isupper((unsigned char)c)&&raw[i-1]!=','&&!isupper((unsigned char)raw[i-1]))out+=' ';
  out+=c;}
 return out;
}
int playback_subtitle_track(){return last_sub_track;}
std::string playback_subtitle_url(){return last_sub_url;}
void playback_force_transcode_once(){force_transcode=true;}
int playback_audio_track(){return last_audio_track;}
bool playback_is_static(){return last_static;}
bool playback_is_remote(){return last_remote;}
void playback_force_server_once(){force_server=true;}
Settings settings;
std::string device_id, data_dir, last_error;
static std::string diagnostic_log_path;
volatile bool g_auth_expired=false;
static std::string field(const char* j,const char* k) {char b[2048]={}; const char* e=j+strlen(j);auto p=find_top_value(j,e,k);if(p&&*p=='"')json_unescape(p+1,e,b,sizeof b);return b;}
static uint64_t number(const char* j,const char* k){auto e=j+strlen(j);auto p=find_top_value(j,e,k);return p?(uint64_t)read_json_int(p,e,0):0;}
std::string json_quote(const std::string& s){std::string o="\"";const char hex[]="0123456789abcdef";for(unsigned char c:s){if(c=='"'||c=='\\'){o+='\\';o+=c;}else if(c<32){o+="\\u00";o+=hex[c>>4];o+=hex[c&15];}else o+=c;}return o+'"';}
std::string encode(const std::string& s){std::string o;const char hex[]="0123456789ABCDEF";for(unsigned char c:s){if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~')o+=c;else{o+='%';o+=hex[c>>4];o+=hex[c&15];}}return o;}
const char *jf_data_path(const char* name){static std::string p;p=data_dir+"/"+name;return p.c_str();}
static void append_log(const std::string& path,const char* message,bool shared=false){
    FILE* file=fopen(path.c_str(),"a");
    if(file){if(shared)fchmod(fileno(file),0644);fprintf(file,"%lld %s\n",(long long)time(nullptr),message);fclose(file);}
}
void plog(const char* message){
    // Settings > System > Debug Logging turns the log off.
    if(data_dir.empty()||!settings.debug_log)return;
    append_log(data_dir+"/app.log",message);
    // Only diagnostic messages reach this file: no passwords, tokens or
    // Quick Connect secrets are logged. The private session folder stays 0700.
    if(!diagnostic_log_path.empty())append_log(diagnostic_log_path,message,true);
}
void crash_log(const char* m){plog(m);}
static bool write_atomic(const char* name,const std::string& text){std::string dest=jf_data_path(name),tmp=dest+".tmp";FILE*f=fopen(tmp.c_str(),"wb");if(!f)return false;chmod(tmp.c_str(),0600);bool ok=fwrite(text.data(),1,text.size(),f)==text.size();if(fflush(f)||fsync(fileno(f)))ok=false;if(fclose(f))ok=false;return ok&&rename(tmp.c_str(),dest.c_str())==0;}
static std::string read_file(const char* n){FILE*f=fopen(jf_data_path(n),"rb");if(!f)return {};char b[8192];size_t z=fread(b,1,sizeof(b)-1,f);fclose(f);b[z]=0;return b;}
static int storage_user=0;   // the PS4 user whose folder this is (Share Sign-in)
bool storage_init(int user){
 storage_user=user;
#ifdef HOST_TEST
 const char* base=getenv("JF_TEST_DATA");data_dir=base?base:"/tmp/jellyfin-ps4-test";mkdir(data_dir.c_str(),0700);
#else
 mkdir("/data/JellyFin-PS4",0700);char dir[128];snprintf(dir,sizeof dir,"/data/JellyFin-PS4/user-%08x",user);data_dir=dir;mkdir(data_dir.c_str(),0700);
 if(mkdir("/data/JellyFin-PS4-logs",0755)==0)chmod("/data/JellyFin-PS4-logs",0755);
 char log_path[160];snprintf(log_path,sizeof log_path,"/data/JellyFin-PS4-logs/user-%08x.log",user);
 diagnostic_log_path=log_path;
#endif
 device_id=read_file("device-id");if(device_id.empty()){char id[80];snprintf(id,sizeof id,"ps4-%08x-%llx-%llx",user,(long long)time(nullptr),(long long)clock());device_id=id;if(!write_atomic("device-id",device_id))return false;}
 auto j=read_file("settings.json");if(!j.empty()){auto b=number(j.c_str(),"bitrate");if(b>=1000000&&b<=20000000)settings.bitrate=(int)b;if(j.find("\"resume\"")!=std::string::npos)settings.resume=number(j.c_str(),"resume")!=0;
  // Settings older than 1.11 ("v" < 11) had Resume off by default: it is on now, once.
  if(number(j.c_str(),"v")<11)settings.resume=true;if(j.find("\"method\"")!=std::string::npos){auto m=number(j.c_str(),"method");settings.method=m<=PLAY_TRANSCODE?(int)m:PLAY_AUTO;}else settings.method=number(j.c_str(),"direct")?PLAY_DIRECT_FILE:PLAY_AUTO;if(j.find("\"saver\"")!=std::string::npos)settings.saver=number(j.c_str(),"saver")!=0;auto delay=number(j.c_str(),"saver_delay");if(delay>=30&&delay<=3600)settings.saver_delay=(int)delay;auto language=field(j.c_str(),"language");if(!language.empty())settings.language=language;if(j.find("\"hd1080\"")!=std::string::npos)settings.hd1080=number(j.c_str(),"hd1080")!=0;
  if(j.find("\"debug\"")!=std::string::npos)settings.debug_log=number(j.c_str(),"debug")!=0;
  settings.stats=number(j.c_str(),"stats")!=0;
  settings.viz=(int)(number(j.c_str(),"viz")%5);
  settings.home_order=field(j.c_str(),"home_order");
  if(j.find("\"home_onnow\"")!=std::string::npos)settings.home_onnow=number(j.c_str(),"home_onnow")!=0;
  settings.download_usb=number(j.c_str(),"dl_usb")!=0;
  if(j.find("\"sub_console\"")!=std::string::npos)settings.sub_console=number(j.c_str(),"sub_console")!=0;
  settings.sub_font=(int)(number(j.c_str(),"sub_font")%SUBFONT_COUNT);settings.sub_colour=(int)(number(j.c_str(),"sub_colour")%SUBCOLOUR_COUNT);
  if(j.find("\"sub_size\"")!=std::string::npos)settings.sub_size=(int)(number(j.c_str(),"sub_size")%SUBSIZE_COUNT);
  if(j.find("\"sub_pos\"")!=std::string::npos)settings.sub_pos=(int)(number(j.c_str(),"sub_pos")%SUBPOS_COUNT);
  if(j.find("\"guide_auto\"")!=std::string::npos)settings.guide_auto=number(j.c_str(),"guide_auto")!=0;
  settings.guide_url=field(j.c_str(),"guide_url");settings.guide_found=field(j.c_str(),"guide_found");
  if(j.find("\"skip_intro\"")!=std::string::npos)settings.skip_intro=(int)number(j.c_str(),"skip_intro")%3;
  if(j.find("\"skip_outro\"")!=std::string::npos)settings.skip_outro=(int)number(j.c_str(),"skip_outro")%3;
  if(j.find("\"volume\"")!=std::string::npos)settings.volume=std::max(0,std::min(100,(int)number(j.c_str(),"volume")));
  if(j.find("\"pic_w\"")!=std::string::npos){settings.pic_aspect=(int)number(j.c_str(),"pic_aspect")%3;settings.pic_w=std::max(50,std::min(110,(int)number(j.c_str(),"pic_w")));settings.pic_h=std::max(50,std::min(110,(int)number(j.c_str(),"pic_h")));
   // Shifts are stored offset by 100: the JSON reader here takes no minus sign.
   settings.pic_x=std::max(-40,std::min(40,(int)number(j.c_str(),"pic_x")-100));settings.pic_y=std::max(-40,std::min(40,(int)number(j.c_str(),"pic_y")-100));}}return true;}
bool save_settings(){return write_atomic("settings.json","{\"v\":11,\"bitrate\":"+std::to_string(settings.bitrate)+",\"resume\":"+std::to_string(settings.resume)+",\"method\":"+std::to_string(settings.method)+",\"saver\":"+std::to_string(settings.saver)+",\"saver_delay\":"+std::to_string(settings.saver_delay)+",\"language\":"+json_quote(settings.language)+",\"hd1080\":"+std::to_string(settings.hd1080)+",\"debug\":"+std::to_string(settings.debug_log)+",\"pic_aspect\":"+std::to_string(settings.pic_aspect)+",\"pic_w\":"+std::to_string(settings.pic_w)+",\"pic_h\":"+std::to_string(settings.pic_h)+",\"pic_x\":"+std::to_string(settings.pic_x+100)+",\"pic_y\":"+std::to_string(settings.pic_y+100)+",\"viz\":"+std::to_string(settings.viz)+",\"volume\":"+std::to_string(settings.volume)+",\"home_order\":"+json_quote(settings.home_order)+",\"skip_intro\":"+std::to_string(settings.skip_intro)+",\"skip_outro\":"+std::to_string(settings.skip_outro)+",\"home_onnow\":"+std::to_string(settings.home_onnow)+",\"dl_usb\":"+std::to_string(settings.download_usb)+",\"guide_auto\":"+std::to_string(settings.guide_auto)+",\"guide_url\":"+json_quote(settings.guide_url)+",\"guide_found\":"+json_quote(settings.guide_found)+",\"sub_console\":"+std::to_string(settings.sub_console)+",\"sub_font\":"+std::to_string(settings.sub_font)+",\"sub_colour\":"+std::to_string(settings.sub_colour)+",\"sub_size\":"+std::to_string(settings.sub_size)+",\"sub_pos\":"+std::to_string(settings.sub_pos)+",\"stats\":"+std::to_string(settings.stats)+"}");}
// Share Sign-in (PS3): one PS4 user lends their sign-in to the console's
// users with none of their own. It is a copy of their session beside the
// users' folders, with whose it is; theirs keeps it up to date.
static const char* SHARED_SESSION="../shared-session.json";
bool g_session_shared=false;
// The access token is saved sealed to this console (session_crypt.h): a copy
// of the file is no use elsewhere. Host tests have no console ID: plain there.
static std::string token_field(){
#ifndef HOST_TEST
 const std::string sealed=seal_token(g_token);
 if(!sealed.empty())return ",\"token_sealed\":"+json_quote(sealed);
 plog("Account: the sign-in could not be sealed; saved as it is");
#endif
 return ",\"token\":"+json_quote(g_token);
}
static std::string session_text(int owner){return "{\"server\":"+json_quote(g_server)+",\"username\":"+json_quote(g_username)+token_field()+",\"userid\":"+json_quote(g_userid)+(owner?",\"owner\":"+std::to_string(owner):"")+"}";}
static bool has_token(const std::string& j){return !field(j.c_str(),"token_sealed").empty()||!field(j.c_str(),"token").empty();}
// A session from before sealing (a plain "token"): sealed when it is next saved.
static bool session_plain=false;
static bool apply_session(const std::string& j){
 std::string token;const std::string sealed=field(j.c_str(),"token_sealed");
 session_plain=false;
 if(!sealed.empty()){
#ifndef HOST_TEST
  if(!open_token(sealed,token)){plog("Account: the saved sign-in was not sealed on this console, or was changed; sign in again");return false;}
#endif
 }else{token=field(j.c_str(),"token");session_plain=!token.empty();}
 snprintf(g_server,sizeof g_server,"%s",field(j.c_str(),"server").c_str());snprintf(g_username,sizeof g_username,"%s",field(j.c_str(),"username").c_str());snprintf(g_token,sizeof g_token,"%s",token.c_str());snprintf(g_userid,sizeof g_userid,"%s",field(j.c_str(),"userid").c_str());
 for(volatile char* p=token.empty()?nullptr:&token[0];p&&p<&token[0]+token.size();++p)*p=0;   // no copy of it left behind
 return g_token[0]&&g_server[0]&&g_userid[0];}
static int shared_owner(){auto j=read_file(SHARED_SESSION);return j.empty()?0:(int)number(j.c_str(),"owner");}
int share_state(){if(g_session_shared)return SHARE_USING;const int owner=shared_owner();return !owner?SHARE_OFF:owner==storage_user?SHARE_MINE:SHARE_OTHER;}
bool share_set(bool on){
 const int state=share_state();if(state==SHARE_USING||state==SHARE_OTHER)return false;
 if(!on){remove(jf_data_path(SHARED_SESSION));plog("Account: sign-in no longer shared");return true;}
 if(!g_token[0])return false;plog("Account: sign-in shared with this console's users");return write_atomic(SHARED_SESSION,session_text(storage_user));
}
bool save_session(){
 // Using someone else's: nothing of theirs is written to this user's folder.
 if(g_session_shared)return true;
 // Shared, and signed in again (a new token): the copy follows.
 if(shared_owner()==storage_user){if(g_token[0])write_atomic(SHARED_SESSION,session_text(storage_user));else remove(jf_data_path(SHARED_SESSION));}
 return write_atomic("session.json",session_text(0));
}
// A user who logged out of a shared sign-in has said no to it: "no-shared"
// in their folder, until they choose it again on the sign-in screen.
std::string shared_name(){
 if(!shared_owner()||shared_owner()==storage_user)return "";
 auto j=read_file(SHARED_SESSION);return has_token(j)?field(j.c_str(),"username"):"";
}
bool share_use(){
 if(shared_name().empty()||!apply_session(read_file(SHARED_SESSION)))return false;
 g_session_shared=true;remove(jf_data_path("no-shared"));plog("Account: using the console's shared sign-in");return true;
}
// Servers whose certificate the viewer trusted at sign-in: one origin a line,
// for the whole console (a shared sign-in uses the same server).
static const char* TRUSTED_SERVERS="../trusted-servers";
static std::vector<std::string> trusted_list(){std::vector<std::string> out;const std::string t=read_file(TRUSTED_SERVERS);size_t at=0;
 while(at<t.size()){size_t end=t.find('\n',at);if(end==std::string::npos)end=t.size();std::string line=t.substr(at,end-at);if(!line.empty()&&line.back()=='\r')line.pop_back();if(!line.empty())out.push_back(line);at=end+1;}return out;}
void trusted_servers_load(){const auto list=trusted_list();http_trust_servers(list);if(!list.empty())plog(("Account: "+std::to_string(list.size())+" server certificate(s) trusted by the viewer").c_str());}
bool trust_server(const std::string& url){
 const std::string origin=http_origin(url);auto list=trusted_list();for(const auto& o:list)if(o==origin){http_trust_servers(list);return true;}
 list.push_back(origin);std::string text;for(const auto& o:list)text+=o+"\n";
 http_trust_servers(list);plog(("Account: the viewer trusts the certificate of "+origin).c_str());return write_atomic(TRUSTED_SERVERS,text);
}
bool load_session(){
 trusted_servers_load();
 g_session_shared=false;
 if(apply_session(read_file("session.json"))){
  // Saved before sealing: sealed now (and the shared copy with it), so no plain token stays on the console.
  if(session_plain){plog("Account: sealing the saved sign-in to this console");save_session();}
  return true;}
 // No sign-in of this user's own: one shared on the console, if any (and not refused).
 if(read_file("no-shared").empty())return share_use();
 return false;
}
static int request(int method,const std::string& path,const std::string& body=""){int st=http_request(method,(std::string(g_server)+path).c_str(),body.c_str(),g_token,responseBuffer,RESPONSE_SIZE);if(st<200||st>=300)last_error=st<0?http_failure_detail():"Server request failed (HTTP "+std::to_string(st)+")";return st;}
bool finish_login(const char* response, const std::string& fallback_username) {
    const auto token = field(response, "AccessToken");
    const char* end = response + strlen(response);
    const char* user = find_top_value(response, end, "User");
    const char* user_end = user ? object_end(user, end) : nullptr;
    const std::string user_json = user_end ? std::string(user, user_end) : "";
    const auto uid = field(user_json.c_str(), "Id");
    auto username = field(user_json.c_str(), "Name");
    if (username.empty()) username = fallback_username;
    if (token.empty() || uid.empty() || token.size() >= sizeof g_token || uid.size() >= sizeof g_userid || username.size() >= sizeof g_username) {
        last_error = "Invalid authentication response"; return false;
    }
    snprintf(g_token, sizeof g_token, "%s", token.c_str());
    snprintf(g_userid, sizeof g_userid, "%s", uid.c_str());
    snprintf(g_username, sizeof g_username, "%s", username.c_str());
    g_auth_expired = false;
    if (!save_session()) plog("Signed in; session could not be saved");
    return true;
}
bool login(const std::string& typed_username, const std::string& password) {
    g_token[0] = g_userid[0] = 0;
    // A stray space typed on the PS4 keyboard makes Jellyfin refuse the name.
    // The password is sent as typed: it may hold spaces.
    const auto first = typed_username.find_first_not_of(" \t");
    const std::string username = first == std::string::npos ? "" : typed_username.substr(first, typed_username.find_last_not_of(" \t") - first + 1);
    int status = request(HTTP_POST, "/Users/AuthenticateByName", "{\"Username\":" + json_quote(username) + ",\"Pw\":" + json_quote(password) + "}");
    if (status == 401) last_error = T("Jellyfin did not accept that username and password. Check them, and that the account is enabled on the server.");
    return status == 200 && finish_login(responseBuffer, username);
}
// A shared sign-in is only put down here, not logged out: it is someone else's.
void logout(){if(g_session_shared){g_session_shared=false;g_token[0]=g_userid[0]=0;g_auth_expired=false;write_atomic("no-shared","1");plog("Account: stopped using the shared sign-in");return;}request(HTTP_POST,"/Sessions/Logout");g_token[0]=g_userid[0]=0;save_session();g_auth_expired=false;}
static std::string first_string(const char* j,const char* e,const char* k){auto a=find_top_value(j,e,k);char b[512]={};if(a&&*a=='[')read_json_string(skip_ws(a+1,e),e,b,sizeof b);return b;}
static std::string decimal(const char* j,const char* e,const char* k){auto p=find_top_value(j,e,k);if(!p||(*p!='-'&&(*p<'0'||*p>'9')))return {};char b[16];snprintf(b,sizeof b,"%.1f",strtod(p,nullptr));return b;}
static Item parse_item(const char* j){Item i;snprintf(i.base.id,sizeof i.base.id,"%s",field(j,"Id").c_str());snprintf(i.base.name,sizeof i.base.name,"%s",field(j,"Name").c_str());snprintf(i.base.type,sizeof i.base.type,"%s",field(j,"Type").c_str());i.overview=field(j,"Overview");i.duration=number(j,"RunTimeTicks")/10000;auto e=j+strlen(j);auto u=find_top_value(j,e,"UserData");if(u){i.resume=number(u,"PlaybackPositionTicks")/10000;auto f=find_top_value(u,e,"IsFavorite");i.favourite=f&&read_json_bool(f,e);f=find_top_value(u,e,"Played");i.played=f&&read_json_bool(f,e);}
 i.collection=field(j,"CollectionType");i.year=(int)number(j,"ProductionYear");i.rating=field(j,"OfficialRating");i.community=decimal(j,e,"CommunityRating");
 i.series=field(j,"SeriesName");i.series_id=field(j,"SeriesId");i.season_id=field(j,"SeasonId");i.season=(int)number(j,"ParentIndexNumber");i.episode=(int)number(j,"IndexNumber");i.tagline=first_string(j,e,"Taglines");
 i.album=field(j,"Album");i.album_id=field(j,"AlbumId");i.artist=field(j,"AlbumArtist");if(i.artist.empty())i.artist=first_string(j,e,"Artists");
 auto backdrops=find_top_value(j,e,"BackdropImageTags");i.backdrop=backdrops&&*backdrops=='['&&*skip_ws(backdrops+1,e)=='"';
 // The detail page shows every billed actor as a card (PS3 Classic); the
 // short cast string is kept for the quick peek.
 auto people=find_top_value(j,e,"People");int actors=0;
 if(people&&*people=='['){auto p=people+1;while(p<e&&i.people.size()<24){p=skip_ws(p,e);if(p>=e||*p==']')break;if(*p==','){++p;continue;}auto next=object_end(p,e);if(!next)break;std::string person(p,next);auto type=field(person.c_str(),"Type"),name=field(person.c_str(),"Name");
  if(type=="Director"&&i.director.empty())i.director=name;
  if(type=="Actor"&&!name.empty()){if(actors<6){if(actors)i.cast+=", ";i.cast+=name;}++actors;Person cast;cast.id=field(person.c_str(),"Id");cast.name=name;cast.role=field(person.c_str(),"Role");cast.image=!field(person.c_str(),"PrimaryImageTag").empty();i.people.push_back(cast);}
  p=next;}}
 auto genres=find_top_value(j,e,"Genres");if(genres&&*genres=='['){auto p=genres+1;for(int n=0;n<3&&p<e;){p=skip_ws(p,e);if(p>=e||*p==']')break;if(*p==','){++p;continue;}if(*p!='"')break;char genre[128];if(!read_json_string(p,e,genre,sizeof genre))break;if(n++)i.genres+=", ";i.genres+=genre;auto q=p+1;bool esc=false;while(q<e&&(esc||*q!='"')){esc=!esc&&*q=='\\';++q;}p=q+1;}}
 return i;}
static bool parse_items(const char* json,Page& next,std::string& error,size_t cap=60){
 auto end=json+strlen(json);auto a=find_top_value(json,end,"Items");next.total=(int)number(json,"TotalRecordCount");if(!a||*a!='['){error="Invalid library response";return false;}a++;
 while(a<end&&next.items.size()<cap){a=skip_ws(a,end);if(*a==']')break;if(*a==','){a++;continue;}auto b=object_end(a,end);if(!b){error="Truncated library response";return false;}std::string obj(a,b);auto i=parse_item(obj.c_str());if(i.base.id[0])next.items.push_back(i);a=b;}if(next.total==0)next.total=(int)next.items.size();return true;
}
static bool parse_items(Page& next,size_t cap=60){return parse_items(responseBuffer,next,last_error,cap);}
static const int MUSIC_TAB_MODES[MUSIC_TABS]={MODE_MUSIC,MODE_ARTISTS,MODE_PLAYLISTS,MODE_GENRES,MODE_SONGS};
static const char* const MUSIC_TAB_NAMES[MUSIC_TABS]={"Albums","Artists","Playlists","Genres","Songs"};
int music_tab_mode(int tab){return MUSIC_TAB_MODES[((tab%MUSIC_TABS)+MUSIC_TABS)%MUSIC_TABS];}
int music_tab_of(int mode){for(int i=0;i<MUSIC_TABS;++i)if(MUSIC_TAB_MODES[i]==mode)return i;return -1;}
const char* music_tab_name(int tab){return MUSIC_TAB_NAMES[((tab%MUSIC_TABS)+MUSIC_TABS)%MUSIC_TABS];}
static std::string page_path(const std::string& parent,int start,const std::string& query,int mode,const std::string& letter){
 // Cards need only their name, year, runtime, synopsis and genres. Cast lists
 // belong to the detail and quick-peek requests: for 60 films they made the
 // response many times larger. Track/source lists are left out likewise.
 std::string path="/Users/"+encode(g_userid)+"/Items?Limit=60&StartIndex="+std::to_string(start)+"&Fields=Overview,Genres&EnableImageTypes=Primary,Backdrop&ImageTypeLimit=1&EnableTotalRecordCount=true";
 if(parent.empty()&&query.empty()&&mode==0)path="/Users/"+encode(g_userid)+"/Views";
 // An actor's filmography, opened from a cast card on the detail page.
 else if(mode==4)path+="&Recursive=true&PersonIds="+encode(parent)+"&IncludeItemTypes=Movie,Series&SortBy=ProductionYear,SortName&SortOrder=Descending";
 // Film, show and music libraries list their films / series / albums
 // wherever they sit in its folders, as Jellyfin's own clients do. The sort
 // ends on DateCreated so items with the same name keep their order between
 // pages: with SortName alone the server could put a film on two pages.
 else if(mode==MODE_MOVIES||mode==MODE_SHOWS||mode==MODE_MUSIC)path+="&ParentId="+encode(parent)+"&Recursive=true&IncludeItemTypes="+(mode==MODE_MOVIES?"Movie":mode==MODE_SHOWS?"Series":"MusicAlbum")+"&SortBy=SortName,ProductionYear,DateCreated&SortOrder=Ascending";
 // An album's tracks by album, not folder: tracks in disc folders (CD1, CD2)
 // or elsewhere left a folder listing empty.
 else if(mode==MODE_ALBUM)path+="&AlbumIds="+encode(parent)+"&Recursive=true&IncludeItemTypes=Audio&SortBy=ParentIndexNumber,IndexNumber,SortName&SortOrder=Ascending";
 // Music tabs, as the PS3 asks for them. Artists and Genres have endpoints of
 // their own; Playlists live in their own library, so they are asked for by
 // type with no ParentId. Songs lists every track, so one without an album
 // tag (which no album lists) is found here.
 else if(mode==MODE_ARTISTS||mode==MODE_GENRES){
  path=std::string(mode==MODE_ARTISTS?"/Artists/AlbumArtists":"/MusicGenres")+"?UserId="+encode(g_userid)+"&ParentId="+encode(parent)+"&Limit=60&StartIndex="+std::to_string(start)+"&EnableImageTypes=Primary&ImageTypeLimit=1&EnableTotalRecordCount=true&SortBy=SortName&SortOrder=Ascending";}
 else if(mode==MODE_PLAYLISTS)path+="&Recursive=true&IncludeItemTypes=Playlist&SortBy=SortName&SortOrder=Ascending";
 else if(mode==MODE_SONGS)path+="&ParentId="+encode(parent)+"&Recursive=true&IncludeItemTypes=Audio&SortBy=SortName,DateCreated&SortOrder=Ascending";
 // An artist's albums read as a discography, oldest first; a genre's likewise.
 else if(mode==MODE_ARTIST||mode==MODE_GENRE)path+=std::string(mode==MODE_ARTIST?"&AlbumArtistIds=":"&GenreIds=")+encode(parent)+"&Recursive=true&IncludeItemTypes=MusicAlbum&SortBy=ProductionYear,SortName&SortOrder=Ascending";
 // A playlist in its own order, which only this endpoint keeps.
 else if(mode==MODE_PLAYLIST)path="/Playlists/"+encode(parent)+"/Items?UserId="+encode(g_userid)+"&Limit=60&StartIndex="+std::to_string(start)+"&Fields=Overview,Genres&EnableImageTypes=Primary&ImageTypeLimit=1&EnableTotalRecordCount=true";
 else if(!parent.empty())path+="&ParentId="+encode(parent)+"&SortBy=SortName,DateCreated&SortOrder=Ascending";
 // The PS3 jump bar: '#' lists names before A, a letter lists names starting with it.
 if(letter=="#")path+="&NameLessThan=A";else if(!letter.empty())path+="&NameStartsWith="+encode(letter);
 if(!query.empty())path+="&Recursive=true&SearchTerm="+encode(query);
 if(mode==1)path+="&Recursive=true&Filters=IsResumable&SortBy=DatePlayed&SortOrder=Descending";
 if(mode==2)path+="&Recursive=true&Filters=IsFavorite";
 if(mode==3)path="/LiveTv/Channels?UserId="+encode(g_userid)+"&Limit=60&StartIndex="+std::to_string(start);
 return path;
}
// Library pages already seen or fetched ahead, keyed by request path. A
// worker fetches the next/previous page while the current one is browsed, so
// paging through a large library does not wait on the server each time.
static pthread_mutex_t page_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t page_changed=PTHREAD_COND_INITIALIZER;
static std::map<std::string,Page> page_cache;
static std::deque<std::string> page_order,prefetch_queue;
static std::set<std::string> prefetch_pending;
static pthread_t page_thread;static bool page_running=false,page_stopping=false;
static void cache_page(const std::string& path,const Page& page){
 if(!page_cache.count(path))page_order.push_back(path);page_cache[path]=page;
 while(page_order.size()>16){page_cache.erase(page_order.front());page_order.pop_front();}
}
static void* prefetch_worker(void*){
 background_priority();
 std::vector<uint8_t> body(RESPONSE_SIZE+1);
 for(;;){
  pthread_mutex_lock(&page_lock);while(prefetch_queue.empty()&&!page_stopping)pthread_cond_wait(&page_changed,&page_lock);
  if(page_stopping){pthread_mutex_unlock(&page_lock);return nullptr;}
  std::string path=prefetch_queue.front();prefetch_queue.pop_front();const std::string url=std::string(g_server)+path,token=g_token;pthread_mutex_unlock(&page_lock);
  int count=http_fetch_binary(url.c_str(),token.c_str(),body.data(),RESPONSE_SIZE);Page page;std::string error;bool ok=false;
  if(count>0){body[count]=0;ok=parse_items((const char*)body.data(),page,error);}
  pthread_mutex_lock(&page_lock);if(ok&&!page_stopping)cache_page(path,page);prefetch_pending.erase(path);pthread_cond_broadcast(&page_changed);pthread_mutex_unlock(&page_lock);
  plog(ok?"Library: next page fetched ahead":"Library: page prefetch failed");
 }
}
void prefetch_page(const std::string& parent,int start,const std::string& query,int mode,const std::string& letter){
 if(start<0||(parent.empty()&&query.empty()&&mode==0))return;
 const auto path=page_path(parent,start,query,mode,letter);
 pthread_mutex_lock(&page_lock);
 if(!page_cache.count(path)&&!prefetch_pending.count(path)){
  if(!page_running){page_stopping=false;page_running=pthread_create(&page_thread,nullptr,prefetch_worker,nullptr)==0;}
  if(page_running){while(prefetch_queue.size()>=4){prefetch_pending.erase(prefetch_queue.front());prefetch_queue.pop_front();}prefetch_pending.insert(path);prefetch_queue.push_back(path);pthread_cond_signal(&page_changed);}
 }
 pthread_mutex_unlock(&page_lock);
}
bool page_ready(const std::string& parent,int start,const std::string& query,int mode,const std::string& letter){
 const auto path=page_path(parent,start,query,mode,letter);pthread_mutex_lock(&page_lock);bool ready=page_cache.count(path)>0;pthread_mutex_unlock(&page_lock);return ready;
}
void page_cache_clear(){pthread_mutex_lock(&page_lock);page_cache.clear();page_order.clear();pthread_mutex_unlock(&page_lock);}
void page_cache_stop(){
 pthread_mutex_lock(&page_lock);bool join=page_running;page_stopping=true;prefetch_queue.clear();pthread_cond_broadcast(&page_changed);pthread_mutex_unlock(&page_lock);
 if(join)pthread_join(page_thread,nullptr);
 pthread_mutex_lock(&page_lock);page_running=page_stopping=false;prefetch_pending.clear();page_cache.clear();page_order.clear();pthread_mutex_unlock(&page_lock);
}
bool fetch_page(const std::string& parent,int start,const std::string& query,int mode,Page& page,const std::string& letter){
 const auto path=page_path(parent,start,query,mode,letter);
 pthread_mutex_lock(&page_lock);
 // A page being fetched ahead is about to land: wait for it, not a second request.
 while(prefetch_pending.count(path)&&!page_stopping)pthread_cond_wait(&page_changed,&page_lock);
 auto cached=page_cache.find(path);if(cached!=page_cache.end()){page=cached->second;pthread_mutex_unlock(&page_lock);return true;}
 pthread_mutex_unlock(&page_lock);
 if(request(HTTP_GET,path)!=200)return false;
 Page next;if(!parse_items(next))return false;page=next;
 pthread_mutex_lock(&page_lock);cache_page(path,page);pthread_mutex_unlock(&page_lock);return true;
}
// "2026-10-28T22:00:00.0000000Z" as a Unix time.
static time_t iso_time(const std::string& s){
 int Y,M,D,h,m,sec;if(sscanf(s.c_str(),"%d-%d-%dT%d:%d:%d",&Y,&M,&D,&h,&m,&sec)!=6)return 0;
 Y-=M<=2;const long long era=(Y>=0?Y:Y-399)/400;const int yoe=(int)(Y-era*400),doy=(153*(M+(M>2?-3:9))+2)/5+D-1,doe=yoe*365+yoe/4-yoe/100+doy;
 return (time_t)((era*146097+doe-719468)*86400+h*3600+m*60+sec);
}
// On Now: the server's airing programmes, each as its channel (so X plays it)
// with the show's name, episode, image and times. A server with no guide of
// its own: the channels the PS4's downloaded guide has something on for.
static bool fetch_on_now(Page& page){
 std::vector<char> body(1024*1024);
 const std::string path="/LiveTv/Programs/Recommended?userId="+encode(g_userid)+"&isAiring=true&limit=24&enableImageTypes=Primary,Thumb&imageTypeLimit=1&fields=ChannelInfo&enableTotalRecordCount=false";
 Page next;
 if(http_request(HTTP_GET,(std::string(g_server)+path).c_str(),"",g_token,body.data(),(int)body.size())==200){
  const char* j=body.data();const char* e=j+strlen(j);const char* a=find_top_value(j,e,"Items");
  if(a&&*a=='['){++a;while(a<e){a=skip_ws(a,e);if(a>=e||*a==']')break;if(*a==','){++a;continue;}const char* b=object_end(a,e);if(!b)break;
   const std::string obj(a,b);a=b;Item i;const std::string channel=field(obj.c_str(),"ChannelId");if(channel.empty())continue;
   snprintf(i.base.id,sizeof i.base.id,"%s",channel.c_str());snprintf(i.base.name,sizeof i.base.name,"%s",field(obj.c_str(),"ChannelName").c_str());snprintf(i.base.type,sizeof i.base.type,"TvChannel");
   i.now_on=field(obj.c_str(),"Name");i.now_sub=field(obj.c_str(),"EpisodeTitle");i.now_start=iso_time(field(obj.c_str(),"StartDate"));i.now_stop=iso_time(field(obj.c_str(),"EndDate"));
   if(obj.find("\"Primary\":")!=std::string::npos)i.now_image=field(obj.c_str(),"Id");
   next.items.push_back(i);}}
 }
 if(next.items.empty()){
  if(http_request(HTTP_GET,(std::string(g_server)+"/LiveTv/Channels?UserId="+encode(g_userid)+"&Limit=300").c_str(),"",g_token,body.data(),(int)body.size())!=200)return false;
  Page channels;std::string error;if(!parse_items(body.data(),channels,error))return false;
  for(auto& c:channels.items){GuideNow g;if(!guide_now_next(c.base.name,g)||g.now.empty())continue;
   c.now_on=g.now;c.now_start=g.now_start;c.now_stop=g.now_stop;if(!g.next.empty())c.now_sub=std::string(T("Next"))+": "+g.next;
   next.items.push_back(c);if(next.items.size()>=24)break;}
 }
 next.total=(int)next.items.size();page=next;return true;
}
// Live search (PS3 ui_search.cpp): any thread, its own buffer -- a broad
// term is the largest answer the app asks for -- and last_error left alone.
// A search answered with nothing is asked once more: a slow server can
// answer a search it gave up on with an empty list.
bool search_library(const std::string& term,Page& page){
 page={};if(term.empty())return true;
 const std::string path="/Users/"+encode(g_userid)+"/Items?SearchTerm="+encode(term)+"&Recursive=true&Limit=60&IncludeItemTypes=Movie,Series,Episode,MusicAlbum,Audio,MusicArtist,BoxSet,Playlist,TvChannel&Fields=Overview,Genres&EnableImageTypes=Primary,Backdrop&ImageTypeLimit=1&EnableTotalRecordCount=true";
 std::vector<char> body(RESPONSE_SIZE+1);
 for(int attempt=0;attempt<2;++attempt){
  if(http_request(HTTP_GET,(std::string(g_server)+path).c_str(),"",g_token,body.data(),(int)body.size())!=200)return false;
  Page next;std::string error;if(!parse_items(body.data(),next,error))return false;page=next;
  if(!page.items.empty())break;
 }
 return true;
}
// Downloads (downloads.cpp, on its worker): what an item stands for -- a
// season or series its episodes, an album its tracks, else itself -- and an
// item as the server describes it, kept beside the downloaded file.
bool download_targets(const Item& item,std::vector<Item>& out){
 out.clear();const std::string type=item.base.type;std::string path;
 if(type=="Season")path="/Users/"+encode(g_userid)+"/Items?ParentId="+encode(item.base.id)+"&IncludeItemTypes=Episode&Recursive=true&SortBy=ParentIndexNumber,IndexNumber&Limit=1000";
 else if(type=="Series")path="/Users/"+encode(g_userid)+"/Items?ParentId="+encode(item.base.id)+"&IncludeItemTypes=Episode&Recursive=true&SortBy=ParentIndexNumber,IndexNumber&Limit=1000";
 else if(type=="MusicAlbum")path="/Users/"+encode(g_userid)+"/Items?AlbumIds="+encode(item.base.id)+"&IncludeItemTypes=Audio&Recursive=true&SortBy=ParentIndexNumber,IndexNumber,SortName&Limit=1000";
 else{out.push_back(item);return true;}
 std::vector<char> body(RESPONSE_SIZE+1);
 if(http_request(HTTP_GET,(std::string(g_server)+path).c_str(),"",g_token,body.data(),(int)body.size())!=200)return false;
 Page page;std::string error;if(!parse_items(body.data(),page,error,1000))return false;out=page.items;return true;
}
std::string item_json(const std::string& id){
 std::vector<char> body(1024*1024);
 if(http_request(HTTP_GET,(std::string(g_server)+"/Users/"+encode(g_userid)+"/Items/"+encode(id)).c_str(),"",g_token,body.data(),(int)body.size())!=200)return {};
 return body.data();
}
// The recent searches: the terms whose results were opened, newest first.
std::vector<std::string> recent_searches(){
 std::vector<std::string> out;const std::string text=read_file("recent-searches.txt");size_t at=0;
 while(at<text.size()&&out.size()<8){size_t end=text.find('\n',at);if(end==std::string::npos)end=text.size();std::string term=text.substr(at,end-at);if(!term.empty())out.push_back(term);at=end+1;}
 return out;
}
void forget_search(const std::string& term){
 std::string text;for(const auto& t:recent_searches())if(t!=term)text+=t+"\n";write_atomic("recent-searches.txt",text);
}
void remember_search(const std::string& term){
 if(term.empty())return;auto same=[&](const std::string& a){if(a.size()!=term.size())return false;for(size_t i=0;i<a.size();++i)if(tolower((unsigned char)a[i])!=tolower((unsigned char)term[i]))return false;return true;};
 std::vector<std::string> terms{term};for(const auto& t:recent_searches())if(!same(t)&&terms.size()<8)terms.push_back(t);
 std::string text;for(const auto& t:terms)text+=t+"\n";write_atomic("recent-searches.txt",text);
}
bool fetch_home_row(HomeRowKind kind,const Item& library,Page& page){
 if(kind==HOME_ONNOW)return fetch_on_now(page);
 const std::string fields="&Fields=Overview,Genres&EnableImageTypes=Primary,Backdrop&ImageTypeLimit=1";std::string path;
 if(kind==HOME_CONTINUE)path="/Users/"+encode(g_userid)+"/Items/Resume?Limit=16&Recursive=true&MediaTypes=Video"+fields;
 else if(kind==HOME_NEXTUP)path="/Shows/NextUp?userId="+encode(g_userid)+"&Limit=16"+fields;
 else{const char* type=library.collection=="tvshows"?"Series":library.collection=="music"?"MusicAlbum":"Movie";path="/Users/"+encode(g_userid)+"/Items?ParentId="+encode(library.base.id)+"&IncludeItemTypes="+type+"&Recursive=true&SortBy=DateCreated&SortOrder=Descending&Limit=16"+fields;}
 // Home loads its rows side by side, so each uses its own buffer and error.
 std::vector<char> body(1024*1024);std::string error;
 if(http_request(HTTP_GET,(std::string(g_server)+path).c_str(),"",g_token,body.data(),(int)body.size())!=200)return false;
 Page next;if(!parse_items(body.data(),next,error))return false;page=next;return true;
}
bool fetch_album_tracks(const std::string& album_id,Page& page){
 const std::string path="/Users/"+encode(g_userid)+"/Items?AlbumIds="+encode(album_id)+"&IncludeItemTypes=Audio&Recursive=true&SortBy=ParentIndexNumber,IndexNumber,SortName&SortOrder=Ascending&Limit=1000";
 if(request(HTTP_GET,path)!=200)return false;Page next;if(!parse_items(next,1000))return false;page=next;return true;
}
int segments_supported(){
 static std::string asked;static int known=-1;
 const std::string who=std::string(g_server)+"|"+g_userid;
 if(asked==who)return known;
 known=-1;
 // Media segments arrived in 10.10.
 if(request(HTTP_GET,"/System/Info/Public")==200){const std::string v=field(responseBuffer,"Version");int major=0,minor=0;
  if(sscanf(v.c_str(),"%d.%d",&major,&minor)==2&&(major<10||(major==10&&minor<10))){known=0;asked=who;plog(("Segments: server "+v+" is older than 10.10").c_str());return known;}}
 const int status=request(HTTP_GET,"/Plugins");
 if(status==200){
  std::string all=responseBuffer;for(char& c:all)c=(char)tolower((unsigned char)c);
  // Any plugin that makes intro / credits segments: Intro Skipper, Chapter
  // Segments, EDL / segment providers.
  known=all.find("intro skipper")!=std::string::npos||all.find("introskipper")!=std::string::npos||all.find("segment")!=std::string::npos?1:0;
 }
 asked=who;plog(known==1?"Segments: a segment plugin is installed":known==0?"Segments: no segment plugin on the server":"Segments: can't tell (the plugin list is for admins); markers are still asked for");
 return known;
}
// A chapter whose name says what it is: an intro (or recap) or the credits.
// Many files name theirs; "Chapter 3" says nothing and is left alone.
static int chapter_kind(std::string name){
 for(char& c:name)c=(char)tolower((unsigned char)c);
 auto has=[&](const char* w){return name.find(w)!=std::string::npos;};
 if(has("intro")||has("opening")||has("recap")||has("previously")||name=="op"||has("cold open"))return 1;
 if(has("credit")||has("ending")||has("outro")||name=="ed"||has("end titles"))return 2;
 return 0;
}
// No markers from the server: the item's chapters named as an intro or the credits.
static std::vector<MediaSegment> chapter_segments(const std::string& item_id){
 std::vector<MediaSegment> out;
 if(request(HTTP_GET,"/Users/"+encode(g_userid)+"/Items/"+encode(item_id)+"?Fields=Chapters")!=200)return out;
 const char* j=responseBuffer;const char* e=j+strlen(j);const uint64_t runtime=number(j,"RunTimeTicks")/10000;
 auto a=find_top_value(j,e,"Chapters");if(!a||*a!='[')return out;++a;
 std::vector<std::pair<uint64_t,int>> chapters;
 while(a<e){a=skip_ws(a,e);if(a>=e||*a==']')break;if(*a==','){++a;continue;}auto b=object_end(a,e);if(!b)break;
  const std::string obj(a,b);chapters.push_back({number(obj.c_str(),"StartPositionTicks")/10000,chapter_kind(field(obj.c_str(),"Name"))});a=b;}
 for(size_t i=0;i<chapters.size();++i){if(!chapters[i].second)continue;
  MediaSegment s;s.outro=chapters[i].second==2;s.start=chapters[i].first;s.end=i+1<chapters.size()?chapters[i+1].first:runtime;
  // An intro is under 5 minutes, the credits under 12: a longer "chapter" is not one.
  const uint64_t length=s.end>s.start?s.end-s.start:0;
  if(length>=5000&&length<=(s.outro?720000ULL:300000ULL))out.push_back(s);}
 if(!out.empty())plog(("Segments: "+std::to_string(out.size())+" from chapter names").c_str());
 return out;
}
std::vector<PlayerChapter> fetch_chapters(const std::string& item_id){
 std::vector<PlayerChapter> out;
 if(request(HTTP_GET,"/Users/"+encode(g_userid)+"/Items/"+encode(item_id)+"?Fields=Chapters")!=200)return out;
 const char* j=responseBuffer;const char* e=j+strlen(j);
 auto a=find_top_value(j,e,"Chapters");if(!a||*a!='[')return out;++a;
 while(a<e&&out.size()<500){a=skip_ws(a,e);if(a>=e||*a==']')break;if(*a==','){++a;continue;}auto b=object_end(a,e);if(!b)break;
  const std::string obj(a,b);PlayerChapter c;c.start=number(obj.c_str(),"StartPositionTicks")/10000;c.name=field(obj.c_str(),"Name");
  // Chapter images: /Items/{id}/Images/Chapter/{index}, made by the server's chapter image task.
  const std::string tag=field(obj.c_str(),"ImageTag");
  if(!tag.empty())c.image="/Items/"+encode(item_id)+"/Images/Chapter/"+std::to_string(out.size())+"?tag="+encode(tag)+"&maxWidth=320&quality=85";
  out.push_back(c);a=b;}
 // A single chapter at the start is no chapters at all.
 if(out.size()<2)out.clear();
 return out;
}
std::vector<MediaSegment> fetch_segments(const std::string& item_id){
 std::vector<MediaSegment> out;
 if(request(HTTP_GET,"/MediaSegments/"+encode(item_id)+"?includeSegmentTypes=Intro&includeSegmentTypes=Outro")!=200)return chapter_segments(item_id);
 const char* j=responseBuffer;const char* e=j+strlen(j);auto a=find_top_value(j,e,"Items");if(!a||*a!='[')return out;++a;
 while(a<e){a=skip_ws(a,e);if(a>=e||*a==']')break;if(*a==','){++a;continue;}auto b=object_end(a,e);if(!b)break;
  const std::string obj(a,b);const std::string type=field(obj.c_str(),"Type");
  // Ticks are 100 ns.
  MediaSegment s;s.outro=type=="Outro";s.start=number(obj.c_str(),"StartTicks")/10000;s.end=number(obj.c_str(),"EndTicks")/10000;
  if((type=="Intro"||type=="Outro")&&s.end>s.start+1000)out.push_back(s);a=b;}
 if(out.empty())return chapter_segments(item_id);
 return out;
}
// Trickplay: "Trickplay":{"<source id>":{"<width>":{"Width":320,"Height":180,
// "TileWidth":10,"TileHeight":10,"ThumbnailCount":541,"Interval":10000,...}}}.
bool fetch_trickplay(const std::string& item_id,const std::string& source_id,TrickplayInfo& out){
 out=TrickplayInfo();
 if(request(HTTP_GET,"/Users/"+encode(g_userid)+"/Items/"+encode(item_id))!=200)return false;
 const char* j=responseBuffer;const char* e=j+strlen(j);
 const char* t=find_top_value(j,e,"Trickplay");if(!t||*t!='{')return false;const char* te=object_end(t,e);if(!te)return false;
 // The entries of an object: each key, and its value's span.
 auto entries=[](const char* p,const char* end,const std::function<bool(const std::string&,const char*,const char*)>& each){
  ++p;while(p<end){p=skip_ws(p,end);if(p>=end||*p=='}')break;if(*p==','){++p;continue;}if(*p!='"')break;
   char key[128]={};if(!read_json_string(p,end,key,sizeof key))break;
   const char* q=p+1;bool esc=false;while(q<end&&(esc||*q!='"')){esc=!esc&&*q=='\\';++q;}
   q=skip_ws(q+1,end);if(q>=end||*q!=':')break;q=skip_ws(q+1,end);
   const char* v_end=*q=='{'?object_end(q,end):nullptr;if(!v_end)break;
   if(!each(key,q,v_end))break;p=v_end;}};
 std::string source;const char* s=nullptr;const char* s_end=nullptr;
 entries(t,te,[&](const std::string& key,const char* v,const char* v_end){if(!s||key==source_id){source=key;s=v;s_end=v_end;}return key!=source_id;});
 if(!s)return false;
 int best_gap=1<<30;
 entries(s,s_end,[&](const std::string&,const char* v,const char* v_end){
  const std::string o(v,v_end);TrickplayInfo info;info.width=(int)number(o.c_str(),"Width");info.height=(int)number(o.c_str(),"Height");
  info.tile_w=(int)number(o.c_str(),"TileWidth");info.tile_h=(int)number(o.c_str(),"TileHeight");info.count=(int)number(o.c_str(),"ThumbnailCount");info.interval_ms=number(o.c_str(),"Interval");
  if(info.width>0&&info.height>0&&info.tile_w>0&&info.tile_h>0&&info.count>0&&info.interval_ms>0){const int gap=abs(info.width-320);if(gap<best_gap){best_gap=gap;out=info;}}
  return true;});
 if(!out.count)return false;
 out.item=item_id;out.source=source;return true;
}
bool fetch_adjacent_episodes(const Item& episode,Item& prev,Item& next,bool& has_prev,bool& has_next){
 has_prev=has_next=false;if(episode.series_id.empty())return false;
 // AdjacentTo: the episode and its neighbours in the whole series' order.
 const std::string path="/Shows/"+encode(episode.series_id)+"/Episodes?userId="+encode(g_userid)+"&AdjacentTo="+encode(episode.base.id)+"&Fields=Overview";
 if(request(HTTP_GET,path)!=200)return false;Page page;if(!parse_items(page))return false;
 int at=-1;for(size_t i=0;i<page.items.size();++i)if(!strcmp(page.items[i].base.id,episode.base.id))at=(int)i;
 if(at<0)return false;
 if(at>0){prev=page.items[at-1];has_prev=true;}
 if(at+1<(int)page.items.size()){next=page.items[at+1];has_next=true;}
 return true;
}
bool fetch_detail(const Item& i,Item& detail){if(request(HTTP_GET,"/Users/"+encode(g_userid)+"/Items/"+encode(i.base.id))!=200)return false;detail=parse_item(responseBuffer);return detail.base.id[0];}
bool parse_preview_item(const char* json,Item& result){result=parse_item(json);return result.base.id[0];}
// One query parameter set, replacing it when the URL has it already.
static void set_url_param(std::string& url,const std::string& name,const std::string& value){
 const auto query=url.find('?');
 if(query!=std::string::npos){size_t at=query+1;
  while(at<url.size()){auto stop=url.find('&',at);if(stop==std::string::npos)stop=url.size();
   if(url.compare(at,name.size()+1,name+"=")==0){url.replace(at,stop-at,name+"="+value);return;}at=stop+1;}}
 url+=(query==std::string::npos?"?":"&")+name+"="+value;
}
// The chosen subtitles, as the server decided to deliver them (playback_subtitle_track/_url).
static void choose_subtitles(const Item& i,const std::string& source,const std::string& source_id,int sub,std::string& url){
 const PlaybackSubtitle s=playback_subtitle(source,sub);
 if(!s.found){plog(("Subtitles: stream "+std::to_string(sub)+" is not in this source").c_str());return;}
 auto with_key=[](std::string address){if(!address.empty()&&address[0]=='/')address=std::string(g_server)+address;
  if(address.find("ApiKey=")==std::string::npos&&address.find("api_key=")==std::string::npos){address+=(address.find('?')==std::string::npos?"?":"&");address+="ApiKey="+encode(g_token);}return address;};
 const std::string what="Subtitles: stream "+std::to_string(sub)+" "+s.codec+(s.external?" (a file beside it)":"")+", delivered "+(s.delivery.empty()?std::string("as nothing said"):s.delivery);
 if(s.delivery=="External"&&!s.delivery_url.empty()){last_sub_url=with_key(s.delivery_url);plog((what+"; drawn here from the server's file").c_str());return;}
 if(last_static){
  // The original file: what is inside it the player draws, whatever the server
  // said; a text file beside it, the server sends as it is.
  if(!s.external&&s.ordinal>0){last_sub_track=s.ordinal;plog((what+"; drawn here, player subtitle track "+std::to_string(s.ordinal)).c_str());return;}
  const std::string ext=s.codec=="subrip"?"srt":s.codec=="webvtt"?"vtt":s.codec;
  if(s.external&&(ext=="srt"||ext=="ass"||ext=="ssa"||ext=="vtt")){last_sub_url=with_key("/Videos/"+encode(i.base.id)+"/"+encode(source_id)+"/Subtitles/"+std::to_string(sub)+"/0/Stream."+ext);plog((what+"; drawn here from the file beside it").c_str());return;}
  plog((what+"; the player cannot show these").c_str());return;}
 // A transcode the server burns them into. Jellyfin 12.2 leaves the method out
 // of the URL for picture subtitles, and has named another track than the one
 // asked for: say both.
 if(!url.empty()){
  set_url_param(url,"SubtitleStreamIndex",std::to_string(sub));set_url_param(url,"SubtitleMethod","Encode");plog((what+"; burned into the picture by the server").c_str());return;}
 plog((what+"; nothing to draw them with").c_str());
}
bool playback_url(const Item& i,int audio,int sub,const std::string& selected_source,std::string& url,std::string& session,std::string& source_id){
 // 720p by default; 1080p (Settings > Playback) lifts the profile's ceiling and the URL's.
 const std::string max_w=settings.hd1080?"1920":"1280",max_h=settings.hd1080?"1080":"720";
 const std::string profile="{\"Name\":\"JellyFin PS4\",\"MaxStreamingBitrate\":"+std::to_string(settings.bitrate)+",\"DirectPlayProfiles\":[{\"Container\":\"mp4,m4v,mkv,mov\",\"Type\":\"Video\",\"VideoCodec\":\"h264\",\"AudioCodec\":\"aac,mp3,ac3,eac3,flac,opus,vorbis\"},{\"Container\":\"mp3,flac,m4a,mp4,aac,ogg,oga,opus,wav,webma,webm\",\"Type\":\"Audio\"}],\"TranscodingProfiles\":[{\"Container\":\"ts\",\"Type\":\"Video\",\"VideoCodec\":\"h264\",\"AudioCodec\":\"aac\",\"Protocol\":\"hls\",\"Context\":\"Streaming\",\"MaxAudioChannels\":\"2\",\"MinSegments\":\"2\",\"BreakOnNonKeyFrames\":true},{\"Container\":\"mp4\",\"Type\":\"Audio\",\"AudioCodec\":\"aac\",\"Protocol\":\"http\",\"Context\":\"Streaming\"}],\"CodecProfiles\":[{\"Type\":\"Video\",\"Codec\":\"h264\",\"Conditions\":[{\"Condition\":\"LessThanEqual\",\"Property\":\"VideoBitDepth\",\"Value\":\"8\",\"IsRequired\":true},{\"Condition\":\"LessThanEqual\",\"Property\":\"Width\",\"Value\":\""+max_w+"\",\"IsRequired\":true},{\"Condition\":\"LessThanEqual\",\"Property\":\"Height\",\"Value\":\""+max_h+"\",\"IsRequired\":true}]},{\"Type\":\"VideoAudio\",\"Codec\":\"aac\",\"Conditions\":[{\"Condition\":\"Equals\",\"Property\":\"AudioSampleRate\",\"Value\":\"48000\",\"IsRequired\":true}]}],\"SubtitleProfiles\":[{\"Format\":\"srt\",\"Method\":\"Encode\"},{\"Format\":\"ass\",\"Method\":\"Encode\"},{\"Format\":\"pgssub\",\"Method\":\"Encode\"}]}";
 const bool live=!strcmp(i.base.type,"TvChannel");
 const bool forced_transcode=force_transcode;force_transcode=false;
 live_stream_id.clear();session.clear();source_id.clear();url.clear();last_static=last_remote=false;last_audio_track=0;last_sub_track=0;last_sub_url.clear();last_method.clear();last_reasons.clear();
 // Live TV: most channels are a plain HTTP stream (an M3U tuner) the player
 // can open itself -- no server transcode to start, and the provider's best
 // variant rather than whichever it lists first. The source is then asked
 // for unopened, so the server starts nothing; other tuners are opened below.
 const bool live_direct=!strcmp(i.base.type,"TvChannel")&&settings.method!=PLAY_TRANSCODE&&!force_server;force_server=false;
 // Auto: the server may send a file the player decodes itself as it is
 // (direct play: no transcode to wait for), or copy its H264 video and
 // convert only the audio (direct stream). Not with burned-in subtitles,
 // which only the server can apply, nor for Live TV. A chosen audio track can
 // go direct: the player selects it in the file, and with its index the server
 // checks that track's codec against the profile.
 // Subtitles the console draws itself (Settings > Subtitles) do not stop it.
 const bool may_direct=!live&&settings.method==PLAY_AUTO&&(sub<0||settings.sub_console)&&!forced_transcode;
 // What the console draws: from inside a file it plays as it is (Embed), and a
 // text file beside it (External), which a transcode gets too. Without these
 // the server burns subtitles into the picture, which means converting it.
 // Embed only for the containers played directly: a transcode's MPEG-TS cannot
 // carry them, so there the server burns picture subtitles in.
 std::string device=profile;
 if(settings.sub_console){device.pop_back();device+=",\"SubtitleProfiles\":[";bool first=true;
  for(const char* format:{"srt","subrip","ass","ssa","vtt","webvtt"}){device+=std::string(first?"":",")+"{\"Format\":\""+format+"\",\"Method\":\"External\"}";first=false;}
  for(const char* format:{"srt","subrip","ass","ssa","vtt","webvtt","pgssub","pgs","dvdsub","mov_text"})device+=std::string(",{\"Format\":\"")+format+"\",\"Method\":\"Embed\",\"Container\":\"mkv,mp4,m4v,mov\"}";
  device+="]}";}
 const bool may_copy=!live&&settings.method!=PLAY_TRANSCODE&&!forced_transcode;
 std::string body="{\"UserId\":"+json_quote(g_userid)+",\"ItemId\":"+json_quote(i.base.id)+",\"DeviceProfile\":"+device+",\"EnableDirectPlay\":"+std::string(may_direct?"true":"false")+",\"EnableDirectStream\":"+(may_copy?"true":"false")+",\"EnableTranscoding\":true,\"AutoOpenLiveStream\":"+std::string(live_direct?"false":"true")+",\"MaxAudioChannels\":2,\"MaxStreamingBitrate\":"+std::to_string(settings.bitrate)+",\"StartTimeTicks\":"+std::to_string(!live&&settings.resume?i.resume*10000:0)+",\"SubtitleStreamIndex\":"+std::to_string(sub);
 if(!selected_source.empty())body+=",\"MediaSourceId\":"+json_quote(selected_source);
 if(audio>=0)body+=",\"AudioStreamIndex\":"+std::to_string(audio);
 body+="}";
 const std::string endpoint="/Items/"+encode(i.base.id)+"/PlaybackInfo?UserId="+encode(g_userid)+"&AutoOpenLiveStream="+(live_direct?"false":"true")+"&IsPlayback=true";
 if(request(HTTP_POST,endpoint,body)!=200)return false;
 std::string reply=responseBuffer;
 plog(playback_response_summary(reply).c_str());
 session=field(reply.c_str(),"PlaySessionId");
 std::string source=select_playback_source(reply,selected_source);
 if(live&&source.empty()&&field(reply.c_str(),"ErrorCode")=="NoCompatibleStream"){
  plog("Live TV: profiled playback returned no source; requesting the channel source catalogue");
  if(request(HTTP_GET,"/Items/"+encode(i.base.id)+"/PlaybackInfo?UserId="+encode(g_userid))!=200)return false;
  reply=responseBuffer;plog(playback_response_summary(reply).c_str());source=select_playback_source(reply,"");
  auto catalog_session=field(reply.c_str(),"PlaySessionId");if(!catalog_session.empty())session=catalog_session;
 }

 if(source.empty()){
  std::string reason=field(reply.c_str(),"ErrorCode");
  last_error=(live?"The server returned no playable Live TV sources":"The server returned no playable media sources")+std::string(reason.empty()?".":" ("+reason+").");
  plog(last_error.c_str());return false;
 }
 if(live_direct){
  const std::string path=field(source.c_str(),"Path"),protocol=field(source.c_str(),"Protocol");
  if(protocol=="Http"&&(path.rfind("http://",0)==0||path.rfind("https://",0)==0)){
   source_id=field(source.c_str(),"Id");url=path;last_remote=true;
   // Which provider, not the whole address: enough to tell failing hosts apart.
   const size_t host_end=path.find('/',path.find("//")+2);
   plog(("Live TV: playing the channel's own stream directly from "+path.substr(0,host_end==std::string::npos?path.size():host_end)).c_str());last_method="Direct from the channel's source";return true;
  }
  plog(("Live TV: source protocol "+(protocol.empty()?std::string("unknown"):protocol)+"; through the server").c_str());
 }
 auto end=source.c_str()+source.size();auto opening=find_top_value(source.c_str(),end,"RequiresOpening");
 auto token=field(source.c_str(),"OpenToken");
 if(opening&&read_json_bool(opening,end)&&field(source.c_str(),"LiveStreamId").empty()){
  if(token.empty()){last_error="The live source requires opening, but the server did not provide an open token.";plog(last_error.c_str());return false;}
  std::string open_body=body;open_body.pop_back();open_body+=",\"OpenToken\":"+json_quote(token)+",\"PlaySessionId\":"+json_quote(session)+"}";
  plog("Live TV: opening the server-provided live source");
  if(request(HTTP_POST,"/LiveStreams/Open",open_body)!=200)return false;
  auto opened_end=responseBuffer+strlen(responseBuffer);auto media=find_top_value(responseBuffer,opened_end,"MediaSource");auto media_end=media?object_end(media,opened_end):nullptr;
  if(!media_end){last_error="The server did not return an opened live source.";plog(last_error.c_str());return false;}
  source.assign(media,media_end);
 }
 source_id=field(source.c_str(),"Id");live_stream_id=field(source.c_str(),"LiveStreamId");url=field(source.c_str(),"TranscodingUrl");
 end=source.c_str()+source.size();auto support=find_top_value(source.c_str(),end,"SupportsDirectStream");
 plog((std::string("Playback source: id=")+source_id+" live="+(!live_stream_id.empty()?"yes":"no")+" transcoding_url="+(!url.empty()?"yes":"no")).c_str());
 // The player's default track is the file's; the details page and the track
 // menu show the one for the console's language (jf_tracks_pick_start). When
 // they differ, ask again for the shown one: the server needs the source id
 // to apply an index, and then checks that track's codec against the profile.
 if(audio<0&&!live&&strcmp(i.base.type,"Audio")!=0&&!source_id.empty()){
  static JFMediaSources shown;memset(&shown,0,sizeof shown);const std::string wrapped="{\"MediaSources\":["+source+"]}";jellyfin_parse_media_sources(wrapped.c_str(),&shown);
  if(shown.n_sources&&shown.source[0].tracks.n_audio>1){const JFTracks& tracks=shown.source[0].tracks;const int wanted=tracks.audio[tracks.default_audio].index;
   if(wanted!=playback_default_audio(source)){plog(("Playback: the server chose audio stream "+std::to_string(playback_default_audio(source))+", the page shows "+std::to_string(wanted)+"; asking for that").c_str());force_transcode=forced_transcode;const std::string same_source=source_id;return playback_url(i,wanted,sub,same_source,url,session,source_id);}}
 }
 const int selected_audio=audio>=0?audio:playback_default_audio(source);
 for(const auto& line:playback_source_report(source,selected_audio))plog(line.c_str());
 auto direct_play=find_top_value(source.c_str(),end,"SupportsDirectPlay");
 const bool direct_flag=direct_play&&read_json_bool(direct_play,end);
 const bool direct_stream_flag=support&&read_json_bool(support,end);
 {const std::string reasons=playback_url_param(url,"TranscodeReasons");last_reasons=readable_reasons(reasons);
  plog(("Playback: server decision SupportsDirectPlay="+std::string(direct_flag?"yes":"no")+" SupportsDirectStream="+(direct_stream_flag?"yes":"no")+" audio_codec="+(playback_url_param(url,"AudioCodec").empty()?std::string("n/a"):playback_url_param(url,"AudioCodec"))+" video_codec="+(playback_url_param(url,"VideoCodec").empty()?std::string("n/a"):playback_url_param(url,"VideoCodec"))+" reasons="+(reasons.empty()?std::string("none"):reasons)+(forced_transcode?" (transcode forced)":"")).c_str());}
 const bool server_direct=may_direct&&url.empty()&&direct_flag;
 if((settings.method==PLAY_DIRECT_FILE||server_direct)&&!live&&!forced_transcode){last_static=true;
  // Original file: the player must select the same track the server checked.
  {const int ordinal=selected_audio>=0?playback_audio_ordinal(source,selected_audio):-1;last_audio_track=ordinal>0?ordinal:0;plog(("Playback: player audio track "+std::to_string(last_audio_track)+" for stream "+std::to_string(selected_audio)+(last_audio_track?"":" (the player chooses)")).c_str());}plog(server_direct?"Playback: direct play (the original file)":"Playback: direct file (setting)");last_method=server_direct?"Direct play":"Direct play (Direct file setting)";last_reasons.clear();url=std::string(g_server)+(strcmp(i.base.type,"Audio")==0?"/Audio/":"/Videos/")+encode(i.base.id)+"/stream?Static=true&MediaSourceId="+encode(source_id)+"&ApiKey="+encode(g_token);}
 else if(url.empty()){
  auto transcode=find_top_value(source.c_str(),end,"SupportsTranscoding");
  if(live&&!live_stream_id.empty()&&!source_id.empty()&&transcode&&read_json_bool(transcode,end)){
   url=std::string(g_server)+"/Videos/"+encode(i.base.id)+"/master.m3u8?MediaSourceId="+encode(source_id)+"&LiveStreamId="+encode(live_stream_id)+"&PlaySessionId="+encode(session)+"&DeviceId="+encode(device_id)+"&VideoCodec=h264&AudioCodec=aac&VideoBitrate="+std::to_string(std::max(1000000,settings.bitrate-192000))+"&AudioBitrate=192000&SegmentContainer=ts&MinSegments=2";
   plog("Live TV: using the opened source with Jellyfin's H264/AAC HLS endpoint");last_method="Transcode (Live TV)";
  }
  auto direct=field(source.c_str(),"DirectStreamUrl");
  if(url.empty()&&!direct.empty()&&support&&read_json_bool(support,end)){url=direct;last_method="Direct stream";}
  if(url.empty()){last_error=live?"The live source opened, but the server did not offer a compatible H264/AAC stream.":"The server did not offer a compatible H264/AAC transcode.";plog(last_error.c_str());return false;}
 }
 // Otherwise the server's TranscodingUrl: converted, for the reasons it gives.
 if(last_method.empty())last_method=live?"Transcode (Live TV)":"Transcode";
 if(!url.empty()&&url[0]=='/')url=std::string(g_server)+url;
 // AvPlayer makes its own HTTP requests and cannot inherit the Authorization header
 // from our API transport. Authenticate same-server URLs when the server
 // has omitted the key; never attach our token to an external provider URL.
 const std::string base=std::string(g_server)+"/";
 // ApiKey, not the legacy api_key that Jellyfin 10.12 turns off by default.
 if(url.rfind(base,0)==0&&url.find("api_key=")==std::string::npos&&url.find("ApiKey=")==std::string::npos&&url.find("apikey=")==std::string::npos){url+=(url.find('?')==std::string::npos?"?":"&");url+="ApiKey="+encode(g_token);}
 if(sub>=0&&!live)choose_subtitles(i,source,source_id,sub,url);
 if(!last_static){url+=(url.find('?')==std::string::npos?"?":"&");url+="MaxWidth="+max_w+"&MaxHeight="+max_h+"&AudioSampleRate=48000&MaxAudioChannels=2";}
 if(url.rfind("http://",0)!=0&&url.rfind("https://",0)!=0){last_error="Unsupported playback URL";return false;}
 return true;
}

static pthread_t report_thread;
static bool report_joinable=false;
static std::atomic<bool> report_busy{false};
struct ReportJob {std::string url,body,token;};
static void* send_report(void* p){auto job=(ReportJob*)p;char response[512];http_request(HTTP_POST,job->url.c_str(),job->body.c_str(),job->token.c_str(),response,sizeof response);delete job;report_busy=false;return nullptr;}
static void flush_reports(){if(report_joinable){pthread_join(report_thread,nullptr);report_joinable=false;}}
void report_playback(const char* event,const Item& i,const std::string& session,const std::string& source,uint64_t ms,bool paused){
 bool live=!strcmp(i.base.type,"TvChannel");
 std::string body="{\"ItemId\":"+json_quote(i.base.id)+",\"MediaSourceId\":"+json_quote(source)+",\"PlaySessionId\":"+json_quote(session)+",\"PositionTicks\":"+std::to_string(live?0:ms*10000)+",\"IsPaused\":"+(paused?"true":"false")+",\"CanSeek\":"+(live?"false":"true")+",\"PlayMethod\":\""+(last_static&&!live?"DirectPlay":"Transcode")+"\"";
 if(!live_stream_id.empty())body+=",\"LiveStreamId\":"+json_quote(live_stream_id);
 body+="}";
 std::string url=std::string(g_server)+"/Sessions/Playing"+event;
 if(!strcmp(event,"/Progress")){
  if(report_busy)return;
  flush_reports();auto job=new ReportJob{url,body,g_token};report_busy=true;
  if(pthread_create(&report_thread,nullptr,send_report,job)==0)report_joinable=true;
  else{delete job;report_busy=false;plog("Unable to start progress report worker");}
 }else{flush_reports();char small[512];http_request(HTTP_POST,url.c_str(),body.c_str(),g_token,small,sizeof small);}
}
void finish_playback(const Item& i,const std::string& session,const std::string& source,uint64_t ms,bool paused){
 flush_reports();
 const bool live=!strcmp(i.base.type,"TvChannel");
 struct Job{std::string stopped_url,stopped_body,encodings_url,close_url,token;};
 auto job=new Job;job->token=g_token;
 job->stopped_url=std::string(g_server)+"/Sessions/Playing/Stopped";
 job->stopped_body="{\"ItemId\":"+json_quote(i.base.id)+",\"MediaSourceId\":"+json_quote(source)+",\"PlaySessionId\":"+json_quote(session)+",\"PositionTicks\":"+std::to_string(live?0:ms*10000)+",\"IsPaused\":"+(paused?"true":"false")+(live_stream_id.empty()?"":",\"LiveStreamId\":"+json_quote(live_stream_id))+"}";
 if(!session.empty())job->encodings_url=std::string(g_server)+"/Videos/ActiveEncodings?DeviceId="+encode(device_id)+"&PlaySessionId="+encode(session);
 if(!live_stream_id.empty())job->close_url=std::string(g_server)+"/LiveStreams/Close?LiveStreamId="+encode(live_stream_id);
 live_stream_id.clear();
 pthread_t thread;
 if(pthread_create(&thread,nullptr,[](void* p)->void*{auto j=(Job*)p;char out[512];
   http_request(HTTP_POST,j->stopped_url.c_str(),j->stopped_body.c_str(),j->token.c_str(),out,sizeof out);
   if(!j->encodings_url.empty())http_request(HTTP_DELETE,j->encodings_url.c_str(),"",j->token.c_str(),out,sizeof out);
   if(!j->close_url.empty())http_request(HTTP_POST,j->close_url.c_str(),"",j->token.c_str(),out,sizeof out);
   delete j;return nullptr;},job)==0)pthread_detach(thread);
 else{char out[512];http_request(HTTP_POST,job->stopped_url.c_str(),job->stopped_body.c_str(),job->token.c_str(),out,sizeof out);delete job;end_playback(session);}
}
void end_playback(const std::string& session){flush_reports();char out[512];if(!session.empty())http_request(HTTP_DELETE,(std::string(g_server)+"/Videos/ActiveEncodings?DeviceId="+encode(device_id)+"&PlaySessionId="+encode(session)).c_str(),"",g_token,out,sizeof out);
 if(!live_stream_id.empty()){http_request(HTTP_POST,(std::string(g_server)+"/LiveStreams/Close?LiveStreamId="+encode(live_stream_id)).c_str(),"",g_token,out,sizeof out);live_stream_id.clear();}}


void app_shutdown(){ page_cache_stop(); flush_reports(); plog("Application workers stopped"); }

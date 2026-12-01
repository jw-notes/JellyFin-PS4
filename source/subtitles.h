// JellyFin [PS] for PS4 - Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// GPL-3.0-or-later, with the attribution terms in NOTICE.
#pragma once
#include <stdio.h>
#include <string>
// Subtitles drawn by the console (PS3 Settings > Subtitles). MPV's libass draws
// text subtitles (SubRip, WebVTT, ASS) in one of three bundled bold faces and
// three looks; PGS and other picture subtitles are drawn as they are. ASS keeps
// its own styling: only a face it names that is not here falls back to the
// chosen one. The server burns subtitles into the picture only when Draw
// Subtitles is set to Server, or when it is converting the video anyway and the
// subtitles are pictures (PGS, DVD).
//
// The faces are the PS3's: Open Sans (the default), Noto Sans and Roboto
// Condensed, all bold. Noto Sans and Roboto Condensed are subset to Latin, and
// the console's libass has no font fallback, so other scripts need Open Sans.
//
// The looks are the PS3's too (vendor/ps3/source/util/subcolor.h): fill,
// outline and outline weight move together.
enum { SUBFONT_OPENSANS, SUBFONT_NOTO, SUBFONT_ROBOCOND, SUBFONT_COUNT };
enum { SUBCOLOUR_WHITE, SUBCOLOUR_YELLOW, SUBCOLOUR_GREY, SUBCOLOUR_COUNT };

inline const char* subtitle_font_label(int font){return font==SUBFONT_NOTO?"Noto Sans":font==SUBFONT_ROBOCOND?"Roboto Cond.":"Open Sans";}
// The family name inside the font file, which is what libass matches.
inline const char* subtitle_font_family(int font){return font==SUBFONT_NOTO?"Noto Sans":font==SUBFONT_ROBOCOND?"Roboto Condensed":"Open Sans";}
inline const char* subtitle_colour_label(int colour){return colour==SUBCOLOUR_YELLOW?"Soft Yellow":colour==SUBCOLOUR_GREY?"Soft Grey":"White";}
// MPV's values: colours as #AARRGGBB, the outline in pixels at 720 lines.
// White and Soft Yellow are opaque with a heavy outline; Soft Grey is slightly
// translucent with a thin one, the quiet option.
struct SubtitleLook { const char* fill; const char* outline; const char* outline_size; };
inline SubtitleLook subtitle_look(int colour){
 if(colour==SUBCOLOUR_YELLOW)return {"#FFFFE79A","#E6000000","3"};
 if(colour==SUBCOLOUR_GREY)return {"#D9E6E8EA","#B4000000","1.5"};
 return {"#FFFFFFFF","#E6000000","3"};
}
// Size and position (PS3 Settings > Subtitles, 3.6.3): settings, for text
// subtitles; a picture subtitle (PGS, DVD) is drawn where and how big it was
// made. The delay belongs to the file being watched, so it is set from the
// player's Options and lasts for that video or a run of episodes.
enum { SUBSIZE_SMALL, SUBSIZE_DEFAULT, SUBSIZE_LARGE, SUBSIZE_XLARGE, SUBSIZE_COUNT };
enum { SUBPOS_LOWER, SUBPOS_DEFAULT, SUBPOS_RAISED, SUBPOS_HIGHER, SUBPOS_HIGHEST, SUBPOS_COUNT };
// Left / Right in Options moves the delay this much; further than the limit is
// a different film, not a timing problem.
constexpr int SUBDELAY_STEP_MS=100,SUBDELAY_MAX_MS=60000;
inline const char* subtitle_size_label(int size){return size==SUBSIZE_SMALL?"Small":size==SUBSIZE_LARGE?"Large":size==SUBSIZE_XLARGE?"Extra Large":"Default";}
inline const char* subtitle_position_label(int pos){return pos==SUBPOS_LOWER?"Lower":pos==SUBPOS_RAISED?"Raised":pos==SUBPOS_HIGHER?"Higher":pos==SUBPOS_HIGHEST?"Highest":"Default";}
// The text size as a share of MPV's own: 80 / 100 / 120 / 140 %, as the PS3.
// It goes to sub-font-size, which plain text follows; sub-scale would also
// enlarge PGS pictures and override an ASS file's own sizes.
inline int subtitle_size_percent(int size){return size==SUBSIZE_SMALL?80:size==SUBSIZE_LARGE?120:size==SUBSIZE_XLARGE?140:100;}
// MPV's sub-margin-y, the gap under the last line in pixels at 720 lines.
// Default is MPV's own 22; Lower sits nearer the edge (a TV that overscans may
// crop it), the others lift the words up to a quarter of the way up.
inline const char* subtitle_margin(int pos){return pos==SUBPOS_LOWER?"8":pos==SUBPOS_RAISED?"60":pos==SUBPOS_HIGHER?"100":pos==SUBPOS_HIGHEST?"180":"22";}
// One step of the delay in `dir` (+1 later, -1 earlier), held to the range.
inline int subtitle_delay_step(int ms,int dir){const int v=ms+(dir<0?-SUBDELAY_STEP_MS:SUBDELAY_STEP_MS);return v>SUBDELAY_MAX_MS?SUBDELAY_MAX_MS:v<-SUBDELAY_MAX_MS?-SUBDELAY_MAX_MS:v;}
// "+1.5 s", "-0.3 s", "0.0 s": the same in every language.
inline std::string subtitle_delay_text(int ms){const int a=ms<0?-ms:ms;char out[32];snprintf(out,sizeof out,"%s%d.%d s",ms>0?"+":ms<0?"-":"",a/1000,(a%1000)/100);return out;}

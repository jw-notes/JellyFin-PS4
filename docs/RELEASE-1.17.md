# Jellyfin [PS] for PS4 - 1.17

## New

- **Sign in over https://, through a reverse proxy.** A server you reach as `https://` (for example behind Caddy, Nginx Proxy Manager or Traefik, to watch away from home) now works. The PS4 checks the server's certificate against its own list of authorities, which is old: a self-signed certificate, or one from a newer authority, is refused. Sign-in then says so and offers **Trust and connect** for that one server. The console remembers it, for every user, and keeps checking every other address. Browsing, artwork and playback then all go over https.
- **Subtitle size and position.** Settings › Subtitles has **Subtitle Size** (Small, Default, Large, Extra Large) and **Subtitle Position** (Lower, Default, Raised, Higher, Highest) for text subtitles. Disc (PGS) subtitles keep the size and place they were made at, and ASS subtitles keep their own styling.
- **Subtitle delay while watching.** While subtitles are on, **Options** has **Subtitle Delay**: Left / Right move them 0.1 s earlier or later (hold to repeat), and X puts them back in step. The delay lasts for the video, or for a run of episodes. For text subtitles, Options also has Subtitle Size and Subtitle Position, which change as you watch.

## Fixed

- **Scrubbing a resumed video jumped to the wrong place** ([#2](https://github.com/jw-notes/JellyFin-PS4/issues/2)). When the server converted a film or episode and you resumed it part way, the app counted time from the resume point while the stream counted from the start of the film, so a scrub, chapter jump or skip landed off by the time you had already watched. The stream now opens at the resume point with the film's own clock, so scrubbing should no longer jump from the wrong place.

## Package

`IV0000-JFPS40000_00-JELLYFINPS400000.pkg` - title ID `JFPS40000`, version `01.17`. Installs over 1.16 and keeps your sign-in and settings.

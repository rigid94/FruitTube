# FruitTube

<p align="center"><img src="icon.png" width="128" alt="The FruitTube logo"></p>

An unofficial YouTube player for the phone in GTA VI, built as a [FruitBasket](https://github.com/hadobedo/FruitBasket) app
for a jailbroken PS5. Search or open Trending on the in-game phone, pick a video, and it plays on the phone's screen
with the sound through the TV. Live broadcasts play too.

FruitTube is not made by, endorsed by or connected to YouTube, Google, Rockstar, Take-Two or SponsorBlock.

![A live broadcast playing in FruitTube on the phone in GTA VI](docs/live.jpg)

It intentionally has no Google login and no YouTube API key. Search and the video streams come through public Invidious servers, or your own; SponsorBlock data comes from SponsorBlock's public API. Videos play on the phone's own screen. Nothing opens the PS5 browser.

## What works

- PS5 keyboard search, Trending, and a controller-friendly result list
- Choosing a result plays it on the Video page: 240p picture on the phone screen, sound through the TV
- Live broadcasts play too, about 15 seconds behind (results that are live say LIVE before the channel's name)
- Play / Pause, and a seek row (Left / Right: 10 seconds, more while held)
- Sections SponsorBlock users marked (sponsor, self-promotion, interaction, intro, outro) are skipped as they come up; the third row turns that off
- A Volume row (Left / Right, 10% steps down to Muted; remembered)
- Several servers to fall back on, and a Server page to pick one or add your own (see [Servers](#servers))
- Playback waits while the phone is away. When the phone comes back and FruitTube is opened again, it returns to the Video page and carries on from where it was; Back on the Video page ends the video

## How playback works

The server's video API (`/api/v1/videos/<id>?local=true`) lists each video's streams as addresses on the server itself. FruitTube takes the 240p H.264 stream (itag 133; 144p or 360p if there is none) and the AAC sound (itag 140, the original language), reads them in pieces with HTTP range requests, and decodes them in the app with FFmpeg (`video/player.c`). Pictures are packed to the 256 x 256 BC7 texture FruitBasket's live page takes (`video/bc7.c`) and stretched over a 16:9 box; sound goes out through FruitBasket's app audio at 48 kHz. The sound handed out is the clock, and the picture follows it.

A server can have several backends and a stream address only works on the one that issued it, so the app follows each address's redirect once and keeps reading from there. When an address is refused later (they go stale), it asks the video API again and carries on from where it was; if that fails too, the Play / Pause row retries from the same position.

A live broadcast comes another way: the video API's `hlsUrl` (asked with `local=true`) names a 240p picture playlist and a sound playlist, both lists of 5-second pieces on the server (MPEG-TS picture, AAC sound) whose addresses differ only in a running number. The app reads each playlist once to find the newest piece, starts two pieces back, and then asks for piece after piece; the player reads them in order as one stream, with the sound's first timestamp as time 0. A live video can be paused but not seeked, SponsorBlock doesn't apply, and if the stream breaks off the app opens it again (up to five times).

Limits: 240p (the texture is 256 pixels square), and only what a server gives openly to an API client. If one puts a browser check in front of its API or streams, the app moves on to another and never tries to get past it.

## Build

FruitTube builds against FruitBasket's SDK, so clone both side by side:

```sh
git clone --branch v0.3.4 https://github.com/hadobedo/FruitBasket
git clone https://github.com/rigid94/FruitTube
cd FruitTube
```

On Linux, with clang, lld, nasm, make, git, Python 3 (NumPy and Pillow) and the
[PS5 payload SDK v0.50](https://github.com/ps5-payload-dev/sdk/releases/tag/v0.50) in `PS5_PAYLOAD_SDK`:

```sh
sh tools/ffmpeg-libs.sh ps5    # once: FFmpeg n7.1.1, only the MP4, MPEG-TS and AAC readers and the H.264 and AAC decoders, into build/ffmpeg/ps5
make                           # build/fruittube.elf
make check                     # FruitBasket's check of the name, icon and version before a release
make release                   # build/install-fruittube.elf, the installer
make send PS5=<console-ip>
```

On Windows, with Docker Desktop running, `build.ps1` does the same inside a container (the `Dockerfile` here is its image):

```powershell
.\build.ps1 ffmpeg
.\build.ps1 release
```

## Install

FruitBasket must be installed and running first, version 0.2.9 or newer (lists, text input, live pages, app audio).
The app is built with the 0.3.4 SDK and was tested on FruitBasket 0.3.8.
Send `install-fruittube.elf` to the console's ELF loader (port 9021): the one from the
[latest release](https://github.com/rigid94/FruitTube/releases/latest), or your own `build/install-fruittube.elf`. FruitTube then starts with FruitBasket
and shows up in its Installed list. `make send` sends the app without installing it: it runs until the console restarts.

The home icon is `icon.png`, an original drawing; `python3 make_icon.py icon.png` redraws it.

FFmpeg is linked in statically under the LGPL (the script's configuration enables no GPL parts). If you pass a build on, pass on `tools/ffmpeg-libs.sh` with it so the same libraries can be rebuilt and relinked.

## Servers

FruitTube gets its searches, Trending and videos from [Invidious](https://github.com/iv-org/invidious) servers. **Server** on the Browse page shows the ones it knows and which is in use.

- **Automatic** (the default) asks the servers in order and moves on when one doesn't answer, refuses, sends a browser check, or names a video it then doesn't send. This is separate for searches, Trending and videos, because many public servers answer searches but don't give videos to apps. A server that failed goes to the back of the line for ten minutes.
- When none of the servers in the app can help, it looks in the [public directory](https://api.invidious.io) for others that say apps may use them, so a new one works without an update of FruitTube.
- **Pick a server** and it is the only one asked, also when it fails: your searches go nowhere else.
- **Add your own server** takes an address such as `https://my.server` or `192.168.1.20:3000` (`http` is assumed on a home network). Leave it empty to remove yours. A self-hosted server is the most reliable choice.
- **Check servers** tries a search and a video on each and shows what it can do. With Automatic this happens by itself the first time the page is opened.

On 26 December 2026 all four servers in the app answered searches and Trending, but only the first, `yt.chocolatemoo53.com`, gave videos to apps. If it goes away, playback needs another public server that allows it, or your own.

The first line of `proxy.txt` in `/data/fruitbasket/apps/fruittube/` on the console still works: a new address there becomes your own server and is picked. It is read at each search.

## Testing

`make test` runs on a PC without a network: the JSON reading (`parse.h`) against saved answers in `testdata/`, the server rules (`servers.h`), and the whole app on FruitBasket's desktop phone with made-up servers that answer, refuse or are gone.

`make live` (after `sh tools/ffmpeg-libs.sh pc`, with `curl`) runs the same app and the real player against the real servers: a search, Trending, a video, a live broadcast, the Server page's check, and a search and a video with a server that doesn't exist in first place.

`make test-player` (after `sh tools/ffmpeg-libs.sh pc`) plays `build/testmedia/video.mp4` and `audio.m4a` through the player on a PC as fast as it decodes: it checks the clock, a seek, picture and sound counts, and writes three pictures (unpacked from the BC7 the phone would get) and the sound as `out.wav` to look at and listen to. With eight consecutive pieces of a live broadcast saved as `build/testmedia/live/v0.ts` .. `v7.ts` and `a0.aac` .. `a7.aac`, it also plays those as a live stream. The two files are a short video's itag 133 and itag 140 streams, saved from the addresses the server's video API gives.

On the console, an empty file in the app's folder runs a check and writes the outcome to `fruittube.log`: `probe` searches for "test", `probetrend` loads Trending, `probeplay` plays the first result for 20 seconds without showing it (downloads, decoding and timing), `probeskip` does the same on a video with marked sections, starting just before the first. `probestale` is `probeskip` with a stream address spoiled mid-way, to check that the app asks for new addresses and carries on. `probelive` searches for a live broadcast and plays the first result for 45 seconds. A check is ignored while the app is open on the phone, and one that is running stops as soon as you search or pick a video. The log holds counts and status codes, never what was typed.

## License

GPL-3.0, like FruitBasket, whose SDK runtime is compiled into the app. See [LICENSE](LICENSE). FFmpeg is LGPL 2.1 or later.

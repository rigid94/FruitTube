# FruitTube

<p align="center"><img src="icon.png" width="128" alt="The FruitTube logo"></p>

An unofficial YouTube player for the phone in GTA VI, built as a [FruitBasket](https://github.com/hadobedo/FruitBasket) app
for a jailbroken PS5. Search or open Trending on the in-game phone, pick a video, and it plays on the phone's screen
with the sound through the TV. Live broadcasts play too.

FruitTube is not made by, endorsed by or connected to YouTube, Google, Rockstar, Take-Two or SponsorBlock.

![A live broadcast playing in FruitTube on the phone in GTA VI](docs/live.jpg)

It intentionally has no Google login and no YouTube API key. Search and the video streams come through the configured Invidious-compatible proxy; SponsorBlock data comes from SponsorBlock's public API. Videos play on the phone's own screen. Nothing opens the PS5 browser.

## What works

- PS5 keyboard search, Trending, and a controller-friendly result list
- Choosing a result plays it on the Video page: 240p picture on the phone screen, sound through the TV
- Live broadcasts play too, about 15 seconds behind (results that are live say LIVE before the channel's name)
- Play / Pause, and a seek row (Left / Right: 10 seconds, more while held)
- Sections SponsorBlock users marked (sponsor, self-promotion, interaction, intro, outro) are skipped as they come up; the third row turns that off
- A Volume row (Left / Right, 10% steps down to Muted; remembered)
- Playback waits while the phone is away. When the phone comes back and FruitTube is opened again, it returns to the Video page and carries on from where it was; Back on the Video page ends the video

## How playback works

The proxy's video API (`/api/v1/videos/<id>?local=true`) lists each video's streams as addresses on the proxy itself. FruitTube takes the 240p H.264 stream (itag 133; 144p or 360p if there is none) and the AAC sound (itag 140, the original language), reads them in pieces with HTTP range requests, and decodes them in the app with FFmpeg (`video/player.c`). Pictures are packed to the 256 x 256 BC7 texture FruitBasket's live page takes (`video/bc7.c`) and stretched over a 16:9 box; sound goes out through FruitBasket's app audio at 48 kHz. The sound handed out is the clock, and the picture follows it.

The proxy has several backends and a stream address only works on the one that issued it, so the app follows each address's redirect once and keeps reading from there. When an address is refused later (they go stale), it asks the video API again and carries on from where it was; if that fails too, the Play / Pause row retries from the same position.

A live broadcast comes another way: the video API's `hlsUrl` (asked with `local=true`) names a 240p picture playlist and a sound playlist, both lists of 5-second pieces on the proxy (MPEG-TS picture, AAC sound) whose addresses differ only in a running number. The app reads each playlist once to find the newest piece, starts two pieces back, and then asks for piece after piece; the player reads them in order as one stream, with the sound's first timestamp as time 0. A live video can be paused but not seeked, SponsorBlock doesn't apply, and if the stream breaks off the app opens it again (up to five times).

Limits: 240p (the texture is 256 pixels square), and only what the proxy serves openly to an API client. If an instance puts a browser check in front of its API or streams, the app says so and plays nothing.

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
The app is built with the 0.3.4 SDK and was tested on FruitBasket 0.3.0.
Send `install-fruittube.elf` to the console's ELF loader (port 9021): the one from the
[latest release](https://github.com/rigid94/FruitTube/releases/latest), or your own `build/install-fruittube.elf`. FruitTube then starts with FruitBasket
and shows up in its Installed list. `make send` sends the app without installing it: it runs until the console restarts.

The home icon is `icon.png`, an original drawing; `python3 make_icon.py icon.png` redraws it.

FFmpeg is linked in statically under the LGPL (the script's configuration enables no GPL parts). If you pass a build on, pass on `tools/ffmpeg-libs.sh` with it so the same libraries can be rebuilt and relinked.

## Proxy

Search and Trending use the proxy's Invidious API (`/api/v1/search`, `/api/v1/trending`); playback uses `/api/v1/videos/<id>?local=true` and the stream addresses in its answer. The default is `PROXY_DEFAULT` in `app.c`, a public instance that lists its API as open on api.invidious.io. Many public instances turn the API off or put a browser check in front of it: the app then says so instead of showing results.

To use another instance without rebuilding, put its address (for example `https://my.instance`) on the first line of `proxy.txt` in `/data/fruitbasket/apps/fruittube/` on the console. It is read at each search. Public instances can disappear or impose rate limits; a self-hosted one is the most reliable.

## Testing

`make test` runs the JSON reading (`parse.h`) on a PC against saved answers in `testdata/`.

`make test-player` (after `sh tools/ffmpeg-libs.sh pc`) plays `build/testmedia/video.mp4` and `audio.m4a` through the player on a PC as fast as it decodes: it checks the clock, a seek, picture and sound counts, and writes three pictures (unpacked from the BC7 the phone would get) and the sound as `out.wav` to look at and listen to. With eight consecutive pieces of a live broadcast saved as `build/testmedia/live/v0.ts` .. `v7.ts` and `a0.aac` .. `a7.aac`, it also plays those as a live stream. The two files are a short video's itag 133 and itag 140 streams, saved from the addresses the proxy's video API gives.

On the console, an empty file in the app's folder runs a check and writes the outcome to `fruittube.log`: `probe` searches for "test", `probetrend` loads Trending, `probeplay` plays the first result for 20 seconds without showing it (downloads, decoding and timing), `probeskip` does the same on a video with marked sections, starting just before the first. `probestale` is `probeskip` with a stream address spoiled mid-way, to check that the app asks for new addresses and carries on. `probelive` searches for a live broadcast and plays the first result for 45 seconds. A check is ignored while the app is open on the phone, and one that is running stops as soon as you search or pick a video. The log holds counts and status codes, never what was typed.

## License

GPL-3.0, like FruitBasket, whose SDK runtime is compiled into the app. See [LICENSE](LICENSE). FFmpeg is LGPL 2.1 or later.

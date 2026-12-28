# TriCord
![License](https://img.shields.io/badge/license-GPLv3-green)
![Platform](https://img.shields.io/badge/platform-Nintendo%203DS-red)
![Downloads](https://img.shields.io/github/downloads/2b-zipper/TriCord/total?style=flat&color=blue)
[![Discord](https://img.shields.io/badge/Discord-%235865F2.svg?style=flat&logo=discord&logoColor=white)](https://discord.gg/quYy9fK8tJ)

Discord client for Nintendo 3DS.

## Disclaimer

> **This project is developed for educational purposes only.**
> This is an unofficial Discord client and is not affiliated with or endorsed by Discord Inc.

This software is provided **"as is"**, and you use it at your own risk. The use of this application is entirely the user's own responsibility. The developers assume no responsibility for:
* Any damages, data loss, or account-related issues.
* Violations of Discord's **Terms of Service (ToS)** resulting from the use of this software.

## Screenshots
![login](screenshots/1.png)
![serverlist](screenshots/2.png)
![hamburger](screenshots/3.png)
![chat](screenshots/4.png)

## Features
- QR code and email/password authentication
- Text messaging with emoji, attachments, embeds, reactions, and replies
- Multi-account support
- Server, channel, and forum thread navigation
- Customizable [themes](THEME_FORMAT.md) and internationalization (EN/JA)
- Send photos, videos and any file from the SD card (up to 10 per message, with a message and spoiler option)
- Take a photo with the console cameras and send it
- Play video (MP4/MOV H.264, WebM VP8) and audio attachments (voice messages, MP3, OGG/Opus, M4A, FLAC, WAV)
- Full-screen image viewer with zoom, save any attachment to the SD card
- Pin / unpin messages, list the pinned messages of a channel and jump to them
- Notifications: inbox screen (hamburger menu), blue pulsing notification light while something is unread, HOME Menu
  notifications while TriCord is in the background (they can open TriCord), optional "stay connected when closed"
- On-screen message keyboard (AZERTY in French, QWERTY otherwise) with accents, emoji picker, server emojis, Markdown
  buttons (bold, italic, strike, underline, code, spoiler), @mention suggestions, a cursor and a live preview
- Send GIFs (Discord's GIF search, trending first) and stickers (the server's and Discord's standard packs)
- Emoji search (English shortcodes and names, French names) in the emoji picker
- Voice channels: the call list shows who has a camera on (CAM) or is streaming (LIVE); the 3DS neither shows nor sends video
- Profiles: View profile (message menu) shows status, bio and what the person is doing (game, music, custom status: friends only), and lets you add, accept, decline or remove a friend; Menu > Add a friend sends a request by username
- Videos start playing while they download
- Notifications with TriCord closed can start with the console, and the in-game list opens TriCord

## Custom Themes
TriCord supports custom themes. You can create your own theme by following the **[Theme Format Specification](THEME_FORMAT.md)**.
Check out the [TriCord-Themes](https://github.com/2b-zipper/TriCord-Themes) repository for sample themes.

## Installation
1. Download the latest release (CIA or 3DSX)
2. Install via FBI (CIA) or place in `/3ds/` (3DSX)
3. Launch and log in with QR code or email/password

### Login Methods

**QR Code** — Scan using the Discord mobile app.

**Email / Password** — Enter your credentials directly on the bottom screen.

**token.txt** — If you cannot use the above methods, you can log in using your Discord token:
1. Create a file named `token.txt` at `sdmc:/3ds/TriCord/token.txt`
2. Paste your Discord token inside (plain text, no extra whitespace)
3. Launch TriCord — it will automatically read the token, log in, and delete the file

> ⚠️ Never share your Discord token with anyone. Treat it like a password.

### ⚠️ Security Notice
The account information is stored in `/3ds/TriCord/accounts`. **Although this file is encrypted, never share it with others.** Sharing this file may allow unauthorized access to your Discord account.

## Building from Source

### Prerequisites
- [devkitPro](https://devkitpro.org/wiki/Getting_Started) with devkitARM

### Build

```bash
git clone https://github.com/2b-zipper/TriCord.git
cd TriCord
make -j$(nproc)                 # no video player
make -j$(nproc) FFMPEG=<prefix>  # with a 3DS FFmpeg built by tools/build_ffmpeg.sh
```

Output: `TriCord.3dsx`, `TriCord.cia`, `TriCord.elf`

## Libraries

### devkitPro Libraries (via devkitPro pacman)
- [libctru](https://github.com/devkitPro/libctru) (zlib License)
- [citro3d](https://github.com/devkitPro/citro3d) (zlib License)
- [citro2d](https://github.com/devkitPro/citro2d) (zlib License)
- [libcurl](https://curl.se/libcurl/) (curl License)
- [mbedtls](https://github.com/Mbed-TLS/mbedtls) (Apache-2.0 OR GPL-2.0-or-later)
- [zlib](https://zlib.net/) (zlib License)

### Bundled Libraries (included in `library/`)
- [RapidJSON](https://github.com/Tencent/rapidjson) (MIT License)
- [stb_image](https://github.com/nothings/stb) (Public Domain / MIT License)
- [qrcodegen](https://github.com/nayuki/QR-Code-generator) (MIT License)
- [mlspp](https://github.com/cisco/mlspp) (BSD 2-Clause License)
- [libdave](https://github.com/discord/libdave) (MIT License)
- [WebRTC AECM](https://github.com/webrtc-mirror/webrtc) (BSD 3-Clause License)
- [libopus](https://opus-codec.org/) (BSD 3-Clause License)
- [ThorVG](https://github.com/thorvg/thorvg) (MIT License)
- [stb_image_write](https://github.com/nothings/stb) (Public Domain / MIT License)
- [FFmpeg](https://ffmpeg.org/) 6.1.2, minimal LGPL build (libavformat, libavcodec, libswresample, libavutil), built by `tools/build_ffmpeg.sh`

### Additional Resources
- CA bundle: [cacert-2025-12-02.pem](https://curl.se/docs/caextract.html) (Mozilla's CA certificate bundle)
- [Twemoji](https://github.com/jdecked/twemoji) (CC-BY 4.0 / MIT License)
- `romfs/emoji_names.txt` (emoji search, `tools/make_emoji_names.pl`): [gemoji](https://github.com/github/gemoji) (MIT)
  and the [Unicode CLDR](https://cldr.unicode.org/) French annotations (Unicode License)
- The notifier's "Start with the console" and boot plan come from [3DS Achievements](https://github.com/LiamTrader43/3ds-Achievements) (GPLv3)

## Usage

**DM/Server/Channel List**
- D-Pad: Navigate | A: Select | B: Back

**Message View**
- D-Pad: Scroll | B: Back | X: Open Menu | Y: Text input
- L or the + button: send a photo / video / file | A on a message with media: play it / view the image
- X menu: play, view, save to SD, reply with a file, pin, pinned messages

**Message keyboard** (Y in a channel, Reply, Edit)
- Touch or D-Pad + A: keys | Y: send | B: erase | L/R: move the cursor | Circle Pad up/down: line | X: letters / symbols / emoji
- Toolbar: B I S U </> || (formatting), @ (mention someone from the channel), :) (server emojis), GIF, Stk (stickers), 3DS (system keyboard), + (attach a file with this text)
- GIF / stickers: D-Pad + A or tap twice: send at once (as a reply when replying) | Y or the bar: search GIFs | L/R: page | B: back
- Emoji picker: the magnifier tab (or L/R past the last category) searches, e.g. "thumbsup", "coeur", "rire"
- SELECT or the x: close and keep the draft

**Notifications** (hamburger menu > Notifications)
- A: open the conversation | X: mark all read | Y: clear | B: back. Settings: blue light, HOME Menu notifications,
  stay connected when closed (screens off, more battery). Reading a channel here or on another device turns the light off.

**Notifications with TriCord closed** (Settings > Notifications with TriCord closed, on by default)
- A small Luma3DS background module (`notifier/`, `0004013000DC0D02.cxi`) keeps checking Discord every minute while
  TriCord is closed: mentions and new DMs turn the notification light blue, add a HOME Menu notification and show a
  banner over the game.
- **In a game: L + R + Down** (changeable: Settings > Notifications shortcut in games) pauses it and lists the notifications. A then A:
  the HOME Menu closes the game and starts TriCord on its Notifications screen (an application jump, as FBI does: HOME
  keeps working in TriCord). X: mark all read, B: back. If the system refuses, a banner says how to open it by hand.
- **Start with the console** (Settings): Luma starts the module at power-on, no need to open TriCord once after each
  boot. Needs Luma 13+ with **Enable game patching** and **Enable loading external FIRMs and modules**. Same method as
  3DS Achievements (`/luma/titles/<module>/exheader.bin`); if a start doesn't reach the HOME Menu it turns itself off.
  Log: `/3ds/TriCord/notifier/autostart.log`.
- Needs Luma3DS with **Enable loading external FIRMs and modules** (hold SELECT at boot). TriCord installs the module
  to `/luma/sysmodules/` and starts it when it opens (once per boot). Logs: `/3ds/TriCord/notifier/notifier.log`.
  The token stays encrypted with the console's own key.

**Media player**
- A: Play/Pause | Left/Right: -/+10 s | L/R: -/+30 s | Up/Down: volume | X: save to SD | B: close | touch the bar to seek
- Playback starts while the file downloads (as Red3D): the file goes to `sdmc:/3ds/TriCord/cache/media` (96 MB max)
  and a jump past what is downloaded restarts the download there (HTTP Range, also for MP4s with their index at the
  end). The thin line under the bar shows how much is downloaded. Sound needs `sdmc:/3ds/dspfirm.cdc`.
  Software decoding on a core of its own (core 2 on a New 3DS, core 1 on an Old 3DS), see "Video size" below.

**Video size** (as Red3D's "auto" quality: software decoding, FFmpeg's C code on the ARM11)
- Played: videos whose smaller side is at most 360 pixels on a New 3DS (640x360, 480x360, 360x640...), 270 on an Old 3DS,
  220 with Settings > Console > Low video quality. Pictures the CPU is late for are dropped against the sound; if the
  picture falls more than a second behind, decoding jumps to where the sound is.
- Bigger videos are not played (Discord offers no smaller version of an attachment, and key frames or a slideshow are not
  a video): the player says so, and X saves the file to the SD card.

**Image viewer**
- L/R: zoom | D-Pad / Circle Pad / touch: move | A: reset | X: save to SD | B: close

Downloads: `sdmc:/3ds/TriCord/downloads`, photos: `sdmc:/3ds/TriCord/photos`

**General**
- Start: Exit the app | Select: Open the hamburger menu | L+R: Toggle Debug Log | R+L: Toggle Stats Overlay

Config: `sdmc:/3ds/TriCord/config.json`

## FAQ

### Is there a possibility of an account ban/suspension?
Because WebSockets are properly implemented, the risk is relatively lower compared to previous Discord clients for the 3DS. However, since it is an unofficial client, I cannot guarantee that the risk is zero. You should assume that there is always a risk of getting banned. As stated in the disclaimer, I take no responsibility for any account bans or suspensions.

### The app crashes while loading guilds
This is caused by your account being in too many servers. Please use a different account with fewer guilds. I plan to improve this as much as possible in the future.

### The app is laggy / crashes frequently
This is due to the 3DS hardware limitations, so there is nothing I can do about it. Especially on the Old 3DS, the RAM is half that of the New 3DS and the CPU is much weaker, making it prone to running slowly. I recommend using a New 3DS for the most comfortable experience. While I might add features exclusive to the New 3DS in the future, rest assured that I will never drop support for the Old 3DS.

### I have a question
Feel free to ask in our [Discord server](https://discord.gg/quYy9fK8tJ).

### I found a bug
Please report it by opening a [GitHub Issue](https://github.com/2b-zipper/TriCord/issues) or by visiting the bug-reports channel in our Discord server.

### I want to add or improve a translation
Please help us translate TriCord into your language on our [Crowdin project](https://crowdin.com/project/tricord). If your language is not listed, you can request it directly by clicking the "Request New Language" button on the Crowdin page.

## License
This project is licensed under the GNU General Public License v3.0 - see the [LICENSE](LICENSE) file for details.

The license texts of TriCord and everything it ships with are in [romfs/licenses](romfs/licenses), which is embedded in the `.3dsx` and `.cia`.

## Credits
- [2b-zipper](https://github.com/2b-zipper) for the main development
- [Str4ky](https://github.com/Str4ky) for the French translation
- [AverageJohtonian](https://github.com/AverageJohtonian) for the Spanish translation
- [RossoDev](https://github.com/RossoDev) for the Italian translation
- [MorrisTheGamer](https://github.com/MorrisTheGamer) for the German translation
- [ReisuErx](https://github.com/ReisuErx) for the Polish translation
- [wiretoscreen](https://github.com/wiretoscreen) for the Brazilian Portuguese translation
- [murloc-tinyfin](https://github.com/murloc-tinyfin) for the Simplified Chinese translation
- [Red3D](https://github.com/xxlplay37/Red3D) for the video player this one is adapted from
- [3DS Achievements](https://github.com/LiamTrader43/3ds-Achievements) (GPLv3) for the background module's overlay, heap,
  Luma kernel calls and in-game menu, and its [Inter](https://rsms.me/inter/) font set (SIL OFL 1.1, `notifier/OFL-Inter.txt`)
- [3DS Recorder](https://github.com/BolgarMaxym97/3ds-recorder) and telegram-3ds for the notification light
- [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) 2.28 (Apache-2.0), built small for the background module
- [Discord Userdoccers](https://github.com/discord-userdoccers/discord-userdoccers) for the documentation of the Discord API
- And all other contributors!

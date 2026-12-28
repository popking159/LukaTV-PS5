<p align="center">
  <img src="sce_sys/icon0.png" width="128" height="128" alt="LukaTV for PS5 Icon" />
</p>

<h1 align="center">LukaTV for PS5</h1>

<p align="center">
  <strong>Native C++20 IPTV client for jailbroken PlayStation 5 consoles (<code>PPSA99100</code>).</strong>
</p>

<p align="center">
  <img alt="Version" src="https://img.shields.io/badge/Version-1.0.0.08-0070D1?style=flat-square" />
  <img alt="Title ID" src="https://img.shields.io/badge/Title_ID-PPSA99100-138FA5?style=flat-square" />
  <img alt="Platform" src="https://img.shields.io/badge/Platform-PlayStation_5-003791?style=flat-square" />
  <img alt="License" src="https://img.shields.io/badge/License-GPL--3.0-blue?style=flat-square" />
</p>

---

## Overview

**LukaTV for PS5** is a full-featured native C++20 IPTV player built for jailbroken PlayStation 5 consoles. It supports **Xtream Codes**, **Stalker / Ministra Portals** (Live TV, Movies, and Series with seasons & episodes), and **M3U playlists** inside a modern dark interface designed for DualSense navigation.

No activation lock is required to use the PS5 version (an optional donation QR screen is available via `[Triangle]`).

### Support Development (Optional Donations)

If you enjoy **LukaTV for PS5**, you can support future updates via:

- <img src="assets/icons/instapay.png" width="18" height="18" align="absmiddle" alt="InstaPay" /> **InstaPay (150 EGP):** [Donate via InstaPay](https://ipn.eg/S/m01098840711/instapay/6fCMPv)
- <img src="assets/icons/paypal.png" width="18" height="18" align="absmiddle" alt="PayPal" /> **PayPal ($5 USD):** [Donate via PayPal](https://paypal.me/MNasr2019)

---

## Key Features

- **Multi-Protocol IPTV Support:**
  - **Xtream Codes API** (Live, Movies, Series, Catch-up / Resume).
  - **Stalker / Ministra Portal** (Live, VOD, and Series seasons/episodes).
  - **M3U / M3U8 Playlists.**
- **Built-In FFmpeg Video Player & Infobar:**
  - Hardware-accelerated / native FFmpeg playback overlay right inside the app.
  - **Right-Stick (`R3`) Scrubbing:** Hold right-stick left or right to fast-rewind or fast-forward.
  - Saved **resume playback points** across Movies & Series, plus quick channel zapping and stream info badges.
- **TMDB Trending & Rich Metadata:**
  - **Trending** division automatically matched against playable items in your active IPTV account.
  - Movie & Series detail pages with backdrop, poster, genres, rating, year, and plot.
  - **Clickable Cast & Director Profiles:** Highlight any cast member or director and press `[X]` to view their bio, photo, and playable filmography from your account.
- **SubDL External Subtitles:**
  - Search and download external subtitles directly from inside the player.
  - Live customization modal for **subtitle color**, **font size**, **vertical position**, and **timing sync**.
- **Global Search Modal:** Built-in on-screen keyboard with scope switching (`All / Live / Movies / Series`).
- **QR Mobile Pairing Portal (port `8787`):** Scan the QR code with a phone on the same Wi-Fi/LAN to add IPTV accounts and enter TMDB / SubDL API keys effortlessly.
- **Modern UI & Extras:**
  - 4 selectable accent themes (**Cyan**, **Green**, **Orange**, **Purple**).
  - **Arabic RTL** text support in plots and titles.
  - **Favourites** category with poster heart indicators.
  - Account remaining-days counter and multi-account management.
  - `[O]` / hold-`[O]` exit confirmation from the Home screen.

---

## Download & Installation

Grab the latest **`LukaTV-PS5-PPSA99100.zip`** from **[GitHub Releases](https://github.com/popking159/LukaTV-PS5/releases/latest)**.

1. Download **`LukaTV-PS5-PPSA99100.zip`** from the latest release.
2. Extract the archive to obtain the **`PPSA99100/`** folder (containing `eboot.bin`, `sce_sys/`, `sce_module/`, and `assets/`).
3. Copy the entire **`PPSA99100/`** folder to `/data/homebrew/PPSA99100/` on your jailbroken PS5 via:
   - **FTP** (e.g. `ftpsrv` + FileZilla), or
   - **USB** (using **PS5-Xplorer** or **Itemzflow** file manager).
4. Launch **LukaTV** from **Itemzflow**, **WebSRV / Homebrew Launcher**, or your PS5 homebrew loader.

---

## DualSense Controls

| Context | Button | Action |
| :--- | :--- | :--- |
| **Global** | `D-Pad` | Navigate menus, categories, cards, and modals |
| **Global** | `X` (Cross) | Select / Open / Play / Confirm |
| **Global** | `O` (Circle) | Back (or exit prompt on Home; hold `O` to exit) |
| **Global** | `Options` | Open Global Search modal |
| **Home** | `Square` | Reload division item & category counts |
| **Home** | `Triangle` | Open optional Donate QR screen |
| **Browse** | `Triangle` | Toggle item in Favourites |
| **Details** | `D-Pad` + `X` | Switch Play / Favourite / Seasons / Cast profiles |
| **Search** | `X` / `Square` / `Triangle` | Type / Space / Delete |
| **Search** | `L1` / `R1` | Switch search scope (`All / Live / Movies / Series`) |
| **Search** | `R2` / `Options` | Run search |
| **Player** | `R3` Hold Left / Right | Fast-rewind / Fast-forward scrubbing |
| **Player** | `O` (Circle) | Hide infobar, or stop playback and return |

---

## Project Structure

```text
LukaTV-PS5/
├── assets/
│   ├── fonts/              # DejaVuSans & DejaVuSans-Bold fonts
│   └── icons/              # Home division, QR, settings & payment icons
├── sce_sys/
│   ├── icon0.png           # PS5 application tile icon
│   └── param.json          # App manifest (PPSA99100, v01.000.003)
├── src/
│   ├── main.cpp            # App state machine, UI screens, modals & DualSense input
│   ├── iptv.cpp / .hpp     # Xtream Codes, Stalker Portal, M3U, TMDB & SubDL clients
│   ├── player.cpp / .hpp   # FFmpeg playback engine & audio/video pipeline
│   ├── renderer.cpp / .hpp # Software/framebuffer UI renderer & FreeType text
│   ├── portal_server.*     # Embedded HTTP QR pairing portal (port 8787)
│   ├── http_client.*       # cURL HTTP/HTTPS client wrapper
│   ├── json.*              # Lightweight JSON parser/serializer
│   ├── qr.*                # QR code generator
│   ├── ps5_platform.*      # PS5 initialization, pad, network & filesystem layer
│   ├── ps5_heap.c          # Custom PS5 heap allocator
│   └── compat_stubs.c      # Platform compatibility stubs
├── tools/ & tooling/       # Build, packaging, libc rebuild & deployment scripts
├── Makefile                # WSL2 / Linux build entry points
├── build.ps1               # Windows PowerShell build wrapper
├── .env.example            # PacBrew static archives & preprocessor definitions
├── LICENSE                 # GNU GPL v3.0
├── NOTICE.md               # Third-party boilerplate attribution
└── README.md
```

---

## Building from Source (Linux / WSL2)

```bash
cp .env.example .env
make deps      # Fetch native PS5 dependencies into .deps/
make pacbrew   # Fetch pinned PacBrew ports sysroot (FFmpeg, cURL, FreeType, etc.)
make app       # Build dist/PPSA99100/ (eboot.bin + assets + sce_sys + sce_module)
cd dist && zip -r -9 LukaTV-PS5-PPSA99100.zip PPSA99100
```

For Windows users running WSL2, `build.ps1` wraps the same build pipeline.

### Automated Releases (GitHub Actions)

This repository includes [`.github/workflows/release.yml`](.github/workflows/release.yml):
- **Push a tag** matching `v*` (e.g. `git tag v1.0.0.09 && git push origin v1.0.0.09`) to automatically build `LukaTV-PS5-PPSA99100.zip` and publish a GitHub Release with an auto-generated **Changelog**, installation guide, SHA-256 checksum, and donation links.
- Or run it manually from the **[Actions tab](https://github.com/popking159/LukaTV-PS5/actions)** (optionally specify `release_tag` to publish a release; leave blank to upload a build artifact only).

---

## Credits & Acknowledgements

- **[BlackBearReloaded/ps5-native-app-boilerplate](https://github.com/BlackBearReloaded/ps5-native-app-boilerplate)** — Native PS5 app build tooling and packaging scripts (see [NOTICE.md](NOTICE.md)).
- **[ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk)** & **PacBrew** — PS5 SDK and prebuilt static libraries.
- **[FFmpeg](https://ffmpeg.org/)**, **[cURL](https://curl.se/)**, **[FreeType](https://freetype.org/)**, **[libpng](http://www.libpng.org/pub/png/libpng.html)**, and **[libjpeg-turbo](https://libjpeg-turbo.org/)**.
- **[TMDB](https://www.themoviedb.org/)** & **[SubDL](https://subdl.com/)** — Optional metadata, Trending, Cast, and external subtitle APIs (user-supplied API keys).

---

## License

Licensed under the [GNU General Public License v3.0](LICENSE).

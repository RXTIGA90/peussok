![PEUSSOK (프쏙)](docs/banner.png)

# PEUSSOK (프쏙)

**A Windows program that makes console games look smoother.**

[**Get the latest version**](https://github.com/RXTIGA90/peussok/releases/latest) · [Website (Korean)](https://rxtiga90.github.io/) · [Will my GPU do?](#gpu-requirements) · [한국어](README.md)

Connect a console (PS5, Switch and so on) to your PC with a capture card. PEUSSOK makes new pictures between the game's own pictures,
so a 30 fps game looks like 60 fps (or 120 fps), and a 60 fps game like 120 fps. This is called "frame generation".

- No OBS or other streaming program needed: just PEUSSOK.
- No capture card? It also works on a remote play window (PS Remote Play, PXPlay) or a PC game. Running PC games can be picked right on the home screen.
- **For PC games it can lie right over the game window.** Mouse and keys still go to the game.
- Free, and the full source is open.

## Download

[Get the latest version (Releases)](https://github.com/RXTIGA90/peussok/releases/latest)

| File | What it is |
|---|---|
| **Peussok-Setup-x.x.x.exe** | Installer (most people want this one) |
| **Peussok-x.x.x-Portable.zip** | Portable: no install, unzip and run Peussok.exe |

The first time, Windows may show "Windows protected your PC". The program is made by one person and is not code-signed.
Click **"More info → Run anyway"**.

## Getting started

Connection order: **console → (HDMI) → capture card → (USB) → PC → (HDMI/DP) → monitor**

1. Connect them in this order and turn the console on. Plug the monitor into the PC's GPU, not into the capture card.
2. Close other programs that use the capture card (OBS and so on).
3. Start PEUSSOK. If there is no picture, pick your capture card in the **Input** tab on the left.
   On a laptop or a PC with two graphics cards, choose your GeForce RTX or Radeon RX under **Card for frame generation** in the same tab. "Auto" may pick the slow built-in graphics.
4. Click the **circle** in the middle of the home screen to turn frame generation on.
5. Click **Start full screen** and play. (Full screen responds faster than a window.)

The first time, try **Find the best settings for this PC** on the home screen. It picks settings that run well on your PC.
For more help, click **Guide** at the bottom left of the program, or read 설명서.txt (Korean) that comes with it.

### Over a PC game

With no capture card connected, the home screen lists the PC games you have open. Click one and frame generation and the overlay start together.
To pick one yourself:

1. Run the game **borderless** (windowed full screen). Exclusive full screen is not supported.
2. In PEUSSOK's **Input** tab, set the input type to **Window** and pick the game window. You can also set it to **Monitor** and pick the monitor the game is on (the whole monitor is covered).
3. Switch on **Show over the game (PC games)** or press **Ctrl+Alt+O**.
4. Bring the game to the front and play. Bringing PEUSSOK to the front hides the overlay for a moment so you can change settings.

- 2x is recommended for a 60 fps game. Going above the monitor's refresh rate adds delay.

## Which settings should I pick?

**Model** (how the new pictures are made)

| Model | Good for |
|---|---|
| **NVIDIA VFG** | NVIDIA RTX 30 or newer. Best picture. Try this first on an RTX card. |
| **NVIDIA DLSS FG** | NVIDIA RTX 30 or newer. Fast scenes are handed to VFG automatically, so less smearing. |
| **RIFE 4.6 / RIFE 4.15 lite** | Most graphics cards, including AMD and Intel. Good picture. RIFE 4.6 is recommended for AMD cards. |
| **FSR 3.1 / AMD FSR 3.1 FG** | Light. Made pictures may look doubled in fast scenes. |

Choosing a model puts in its **recommended settings** (latency preset, start early, protections).
Your changes are kept per model. "Recommended for this model" in a setting's description shows the recommended value.

**Multiplier** (how many pictures from one original)
- 30 fps game: 2x = 60 fps, 4x = 120 fps
- 60 fps game: 2x = 120 fps
- No need to go above your monitor's refresh rate (Hz). On a 60 Hz monitor, 2x is enough for a 30 fps game.

**Preset** (quick response or smooth picture first)
- Start with the model's recommendation (**Balanced** for NVIDIA VFG, DLSS FG and RIFE; **Instant** for FSR 3.1 and AMD FSR 3.1 FG).
- **Instant** for shooting and fighting games, where response matters.
- **Quality** if you prefer the smoothest motion.

**Frame rhythm**
- **Even** (default): every frame at the same interval, the smoothest.
- **Latency first**: each frame as soon as it is ready, shorter delay (about 7 ms with NVIDIA VFG and RIFE), a little less even.

**Latency** in the line at the top of the home screen is the time from an original arriving to the screen, so it changes as soon as you change the preset or frame rhythm.
**Making** beside it is the graphics card's time to make the frames (3 pictures at 4x, 1 at 2x).

## Features

- **6 frame generation models**: NVIDIA VFG, NVIDIA DLSS FG, AMD FSR 3.1 FG, FSR 3.1, RIFE 4.6, RIFE 4.15 lite
- **RTX 30 support**: NVIDIA VFG, DLSS FG and DLSS 5 also work on RTX 30 cards such as the RTX 3070.
- **DLSS 5**: a more lifelike game picture (strength 1-5, smoother skin, less flicker). The needed file is included; nothing else to download.
- **Recording**: saves what you see (made pictures included), or only the original game picture, with sound to MP4 (Ctrl+Alt+R).
- **G-SYNC / FreeSync monitors**: smooth, without flicker.
- **Text and icon protection**: keeps health bars, subtitles, map icons, the compass and other fixed text and icons (HUD) from getting distorted.
- **Benchmark**: measures which resolutions and multipliers each model can handle on your PC and gives a score (RTX 5080 = 1000).
- **Choice of graphics card**: with two or more cards, pick the one to use in the Input tab.
- **Console HDR input**: if HDR is on at the console, color banding (in skies, for example) is reduced.
- **Remote play and PC games**: choose "Window" or "Monitor" as the input, no capture card needed.
- **Over the game**: the made picture lies right over a PC game window; input still goes to the game (Ctrl+Alt+O).
- **Recommended settings per model**: choosing a model puts in what suits it, and your changes are kept per model.
- **Guide**: the button at the bottom left points out the important places one by one (including how to cut delay).
- **Most capture cards work**, including cheap USB ones.
- If something goes wrong, the model is restarted or another one is used automatically.
- Korean and English

## Delay (response time)

Frame generation makes the picture come out a little later. The table shows how much time PEUSSOK adds between the picture arriving
from the capture card and it going to the monitor. (The console, capture card and monitor's own delay are not included. 1000 ms = 1 second.)

Measured on: RTX 5080, 4K, 30 fps game, default settings, in ms

| Model | Instant | Fast | Balanced | Quality |
|---|---|---|---|---|
| NVIDIA VFG 2x | 17 | 18 | 21 | 21 |
| NVIDIA VFG 3x | 24 | 25 | 28 | 28 |
| NVIDIA VFG 4x | 28 | 28 | 31 | 31 |
| NVIDIA DLSS FG 2x | 19 | 22 | 23 | 24 |
| NVIDIA DLSS FG 3x | 27 | 28 | 30 | 31 |
| NVIDIA DLSS FG 4x | 35 | 35 | 35 | 36 |
| RIFE 4.6 2x | 17 | 20 | 21 | 21 |
| RIFE 4.15 lite 2x | 18 | 20 | 22 | 22 |
| FSR 3.1 2x | 15 | 18 | 20 | 24 |
| AMD FSR 3.1 FG 2x | 16 | 18 | 20 | 25 |

- **A bigger multiplier adds more delay** (2x → 4x: about +9 ms). If response matters, use 2x.
- The table was measured with an earlier version. In 1.2.1, NVIDIA VFG 4x takes about 3-4 ms more because it protects the game's text.
- A 60 fps game has less delay than the table.
- DLSS 5 adds about 3-7 ms.
- Setting **Frame rhythm** to *Latency first* makes it shorter (VFG 4x: 30 → 23 ms). It does not flicker on G-SYNC monitors.
- **Latency** in the program is the value used in this table (arrival → screen). **Making** (the "Making time" card in the data) is the graphics card's time to make the frames.

<details>
<summary>Why is there a delay? (details)</summary>

A picture between originals A and B can only be made once B has arrived. And for even motion it has to be shown before B.
So B waits while the made pictures are on screen. This is the same for every program that fills in between pictures.

For a 30 fps game (originals 33.3 ms apart), from the moment original B arrives until it is on screen:

| Step | What happens | Time |
|---|---|---|
| Copy | the picture goes to the graphics card | about 0.04 ms |
| Make | the picture between A and B is made (2x) | VFG 3.2 · DLSS FG 6.2 · RIFE 4.5 · FSR 3.1 2.7 ms |
| Text protection | text over the game is kept sharp | 0.2-0.6 ms |
| **Show made pictures** | B waits meanwhile | **2x 16.7 · 3x 22.2 · 4x 25 ms** |
| Present | handed to the monitor at its refresh | 0-1.4 ms |

Most of it is showing the made pictures. A 60 fps game has half the interval, so half this time.

PEUSSOK starts making the picture when about 93% of the original has arrived, which hides part of the making time.
The presets (Instant to Quality) mostly change how early it starts.

#### Measured per model (ms)

"First made out" is the time from the whole original arriving to the first made picture on screen. Below zero means it was out before the original had fully arrived.

| Model / preset | Make | First made out | Shown | Rest | Total |
|---|---|---|---|---|---|
| VFG 2x Instant | 3.2 | −1.5 | 16.7 | 1.4 | **16.6** |
| VFG 2x Fast | 3.2 | 1.4 | 16.7 | 0.1 | **18.2** |
| VFG 2x Balanced | 3.2 | 3.7 | 16.7 | 0.3 | **20.7** |
| VFG 2x Quality | 3.1 | 3.6 | 16.7 | 0.7 | **21.0** |
| VFG 4x Fast | 15.2* | 1.8 | 25 | 1.0 | **27.8** |
| VFG 4x Quality | 10.1* | 5.3 | 25 | 0.5 | **30.8** |
| DLSS FG 2x Fast | 6.2 | 4.1 | 16.7 | 0.6 | **21.4** |
| DLSS FG 2x Fast + DLSS 5 | 9.1 | 7.8 | 16.7 | 0.7 | **25.2** |
| DLSS FG 3x Fast | 14.0* | 5.1 | 22.2 | 0.3 | **27.6** |
| DLSS FG 4x Fast | 15.6* | 4.4 | 25 | 0 | **29.4** |
| RIFE 4.6 2x Fast | 4.5 | 2.4 | 16.7 | 0.5 | **19.6** |
| FSR 3.1 2x Instant | 1.7 | −2.9 | 16.7 | 1.4 | **15.2** |

\* 3x/4x: the time for all pictures of a pair. After the first is out, the others are made while it is shown, so most of this is hidden.

- At 2x the models differ by their making time (FSR 3.1 shortest, DLSS FG longest).
- The DLSS FG values include the fast scenes that VFG makes.
- Where a game often misses frames, PEUSSOK waits one frame more for a moment so it does not stutter (about +10 ms, for 4 seconds).

</details>

## GPU requirements

For a PC that runs only PEUSSOK. 30 → 60 means a 30 fps game shown at 60 fps.

| What you want | Minimum (RIFE 4.6) | Recommended (NVIDIA VFG, Medium quality) | GPU memory |
|---|---|---|---|
| 1080p/1440p, 30 → 60 | RX 6600 · RTX 3050 Ti Laptop | **RTX 5050** | 4 GB or more, 8 GB recommended |
| 1080p/1440p, up to 120 fps | RX 6600 · RTX 3050 Ti Laptop (RX 6600: up to 30 → 90 at 1080p) | **RTX 5060** | 4 GB or more, 8 GB recommended |
| 4K, 30 → 60 | RX 6600 · RTX 3050 Ti Laptop | **RTX 5050** | 4 GB or more, 8 GB recommended |
| 4K, up to 120 fps | RTX 5050 (115 fps on average) | **RTX 5060** | 8 GB |
| 4K + DLSS 5, 30 → 60 | RTX 5060 | **RTX 5060 Ti 16GB** | 8 GB or more, 12 GB recommended |
| 4K + DLSS 5, up to 120 fps | RTX 5070 (114 fps on average) | **RTX 5070 Ti** | 12 GB or more, 16 GB recommended |

- Running the game on the same PC needs a faster GPU.
- RTX 50 results were measured on an RTX 5080 slowed down to match each card. Real cards may be a little slower.
- The RTX 50 results used PEUSSOK 1.2.0. RX 6600 and RTX 3050 Ti Laptop are real cards, measured with a test build just before 1.2.1.

## What you need

- Windows 10/11 (64-bit)
- A capture card (not needed for remote play or PC game windows)
- A graphics card with DirectX 11 and Vulkan 1.2 (most current NVIDIA, AMD and Intel cards)
- For NVIDIA VFG, DLSS FG and DLSS 5: NVIDIA RTX 30 series or newer

Tested on: RTX 5080 + AVerMedia GC573 (4K), RTX 3070 (1080p, 144 Hz monitor), a cheap USB capture card (1080p 30 fps), RX 6600 and RTX 3050 Ti Laptop (benchmark).
If you try other capture cards or graphics cards, please share your results in [Issues](https://github.com/RXTIGA90/peussok/issues).

## Good to know

- **No picture?** Turn off HDCP in the console's settings (PS5: Settings → System → HDMI).
- **No streaming.** To stream, use a program such as OBS separately.
- **Full screen is faster than a window** (a window adds 7-11 ms).
- **Over the game** works with borderless games only. While it is on, the frame rhythm switches to "Latency first".
- In a quick camera turn, the edges of the screen (what comes in from outside) can be a little blurry.
- Remote play pictures are compressed, so results are a little below a capture card.
- If the graphics card cannot keep up, DLSS 5 is worked out only once every 2-6 original pictures, and fewer new pictures are made for a while. The home screen tells you.
- When running or turning very fast, vertical stripes may show at the very bottom of the screen, or icons at the edge of a map may look doubled for a moment.
- During monitor capture, the PEUSSOK window is hidden from other capture programs (OBS and so on), so it does not capture itself.
- The console's HDR brightness cannot be taken in as is (the capture card hands over an SDR picture).

## Privacy

PEUSSOK sends none of your data anywhere.
It downloads from NVIDIA's server (pypi.nvidia.com) only if the NVIDIA VFG files are damaged and you click "Download again".

## Build it yourself (for developers)

<details>
<summary>Show</summary>

Windows, Git Bash, PowerShell:

```
powershell -ExecutionPolicy Bypass -File engine-src/tools/Get-Toolchain.ps1
powershell -ExecutionPolicy Bypass -File engine-src/engine/Build-Engine.ps1
bash build.sh
```

For the installer, portable and source zip: `Build-Release.ps1 -Runtime <a PEUSSOK folder with the runtime files> -Out <folder>`.
DLSS FG and AMD FSR 3.1 FG need the NVIDIA and AMD SDKs (`PK_DLSSG_SRC`, `PK_AMDFG_SRC`); without them only these two models are left out.

</details>

## License

[GPL-3.0](LICENSE) with an [exception](LICENSE-EXCEPTION.txt) for the NVIDIA and AMD libraries. Parts made by others:
[engine-src/engine/THIRD_PARTY_NOTICES.txt](engine-src/engine/THIRD_PARTY_NOTICES.txt) and the licenses folder. The name and the icon are not covered by the license.
NVIDIA, GeForce, DLSS and G-SYNC are trademarks of NVIDIA Corporation; AMD and FidelityFX are trademarks of AMD.
A personal project, not related to or endorsed by NVIDIA, AMD or any capture card maker.

Code contributions (PRs) are not taken for now. Bug reports and feedback are very welcome in [Issues](https://github.com/RXTIGA90/peussok/issues).

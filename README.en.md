![PEUSSOK (프쏙)](docs/banner.png)

# PEUSSOK (프쏙)

**A Windows program that makes console games look smoother.**

[Website (Korean)](https://rxtiga90.github.io/) · [Will my GPU do?](#gpu-requirements) · [한국어](README.md)

Connect a console (PS5, Switch and so on) to your PC with a capture card. PEUSSOK makes new pictures between the game's own pictures,
so a 30 fps game looks like 60 fps (or 120 fps), and a 60 fps game like 120 fps. This is called "frame generation".

- No OBS or other streaming program needed: just PEUSSOK.
- No capture card? It also works on a remote play window (PS Remote Play, PXPlay) or a [PC game](#over-a-pc-game).
- Free, and the full source is open.

## Download

**[Get the latest version](https://github.com/RXTIGA90/peussok/releases/latest)**

| File | What it is |
|---|---|
| **Peussok-Setup-x.x.x.exe** | Installer (most people want this one) |
| **Peussok-x.x.x-Portable.zip** | Portable: no install, unzip and run Peussok.exe |

The first time, Windows may show "Windows protected your PC". The program is made by one person and is not code-signed.
Click **"More info → Run anyway"**, then **"Yes"** when Windows asks for permission.

## Getting started

Connection order: **console → (HDMI) → capture card → (USB) → PC → (HDMI/DP) → monitor**

1. Connect them in this order and turn the console on. Plug the monitor into the PC's GPU, not into the capture card.
2. Close other programs that use the capture card (OBS and so on).
3. Start PEUSSOK. If there is no picture, pick your capture card in the **Input** tab on the left.
   On a laptop or a PC with two graphics cards, choose your GeForce RTX or Radeon RX under **Card for frame generation** in the same tab. "Auto" may pick the slow built-in graphics.
4. Click the **circle** in the middle of the home screen to turn frame generation on.
5. Click **Start full screen** and play. (Full screen is 7-11 ms faster than a window.)

The first time, try **Find the best settings for this PC** (the benchmark) on the home screen. It measures which resolutions and multipliers each model can handle, picks settings that suit your PC and gives a score (RTX 5080 = 1000).
For more help, click **Guide** at the bottom left of the program, or read 설명서.txt (Korean) that comes with it.

### Over a PC game

The made picture lies right over the PC game window, and mouse and keys still go to the game. Run the game **borderless** (windowed full screen); exclusive full screen is not supported.

With no capture card connected, the home screen lists the PC games you have open. Click one and frame generation and the overlay start together.
To pick one yourself:

1. In PEUSSOK's **Input** tab, set the input type to **Window** and pick the game window. You can also set it to **Monitor** and pick the monitor the game is on (the whole monitor is covered).
2. Switch on **Show over the game (PC games)** or press **Ctrl+Alt+O**.
3. Bring the game to the front and play. Bringing PEUSSOK to the front hides the overlay for a moment so you can change settings.

While the overlay is on, the frame rhythm switches to "Latency first".

You can also use **DLSS 5 alone**, without frame generation; **Ctrl+Alt+D** turns it on and off while you play. With nothing switched on, PEUSSOK rests and hardly affects the speed of the game. Sharpness counts as switched on, so set it to 0 as well if you want it to rest completely.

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
- Stay within your monitor's refresh rate (Hz); going above it adds delay. On a 60 Hz monitor, 2x is enough for a 30 fps game.

**Preset** (quick response or smooth picture first)
- Start with the model's recommendation (**Balanced** for NVIDIA VFG, DLSS FG and RIFE; **Instant** for FSR 3.1 and AMD FSR 3.1 FG).
- **Instant** for shooting and fighting games, where response matters.
- **Quality** if you prefer the smoothest motion.

**Frame rhythm**
- **Even** (default): every frame at the same interval, the smoothest.
- **Latency first**: each frame as soon as it is ready, shorter delay (about 7 ms with NVIDIA VFG and RIFE), a little less even.

## Features

- **DLSS 5** (NVIDIA RTX 30 or newer): a more lifelike game picture (strength 1-10, local light, softer skin, face filter, less flicker). The Color tab offers three DLSS 5 looks: lifelike, "Camera" (like filmed footage) and the game's own colors. A split view shows it with and without DLSS 5. The needed file is included; nothing else to download.
- **Color tab**: set brightness, contrast, shadows, saturation, warmth and tint yourself, side by side with the original colors. It does not apply to a console HDR signal.
- **Picture cleanup**: sharpness, noise reduction and edge smoothing, each one optional.
- **Recording**: saves what you see (made pictures included), or only the original game picture, with sound to MP4 (Ctrl+Alt+R).
- **G-SYNC / FreeSync monitors**: smooth, without flicker.
- **Text and icon protection**: keeps health bars, subtitles, map icons, the compass and other fixed text and icons (HUD) from getting distorted.
- **Console HDR input**: if HDR is on at the console, color banding (in skies, for example) is reduced. HDR brightness itself does not come through, because the capture card hands over an SDR picture.
- **Most capture cards work**, including cheap USB ones.
- If something goes wrong, the model is restarted or another one is used automatically.
- Korean and English

## Delay (response time)

Frame generation makes the picture come out a little later. The table shows how much time PEUSSOK adds between the picture arriving
from the capture card and it going to the monitor. (The console, capture card and monitor's own delay are not included. 1000 ms = 1 second.)

Measured on: RTX 5080, 4K, 30 fps game, default settings (VFG quality on Medium), in ms

| Model | Instant | Fast | Balanced | Quality |
|---|---|---|---|---|
| NVIDIA VFG 2x | 21 | 24 | 26 | 25 |
| NVIDIA VFG 3x | 28 | 29 | 31 | 31 |
| NVIDIA VFG 4x | 33 | 33 | 33 | 33 |
| NVIDIA DLSS FG 2x | 23 | 24 | 26 | 26 |
| NVIDIA DLSS FG 3x | 30 | 29 | 31 | 31 |
| NVIDIA DLSS FG 4x | 34 | 35 | 34 | 33 |
| RIFE 4.6 2x | 21 | 22 | 24 | 24 |
| RIFE 4.15 lite 2x | 21 | 23 | 25 | 25 |
| FSR 3.1 2x | 17 | 23 | 25 | 25 |
| AMD FSR 3.1 FG 2x | 26 | 26 | 26 | 26 |

- **A bigger multiplier adds more delay** (2x → 4x: about +7-12 ms). If response matters, use 2x.
- A 60 fps game has less delay than the table.
- DLSS 5 adds about 2-4 ms.
- NVIDIA VFG quality on **High** is slower than Medium: about 9 ms more at 2x and 11 ms at 3x. Auto starts at Medium and goes down to Low when the card cannot keep up.
- **Latency** at the top of the program's home screen is the value used in this table (arrival → screen). **Making** beside it is the graphics card's time to make the frames (3 pictures at 4x, 1 at 2x).

<details>
<summary>Why is there a delay? (details)</summary>

A picture between originals A and B can only be made once B has arrived. And for even motion it has to be shown before B.
So B waits while the made pictures are on screen. This is the same for every program that fills in between pictures.

For a 30 fps game (originals 33.3 ms apart), from the moment original B arrives until it is on screen:

| Step | What happens | Time |
|---|---|---|
| Copy | the picture goes to the graphics card | about 0.04 ms |
| Make | the picture between A and B is made (2x Balanced) | VFG 3.9 · DLSS FG 5.5 · RIFE 4.2 · FSR 3.1 5.4 ms |
| Text protection | text over the game is kept sharp | 0.2-0.6 ms (about 2-3 ms with VFG) |
| **Show made pictures** | B waits meanwhile | **2x 16.7 · 3x 22.2 · 4x 25 ms** |
| Present | handed to the monitor at its refresh | 1.6-4.3 ms |

Most of it is showing the made pictures. A 60 fps game has half the interval, so half this time.

PEUSSOK starts making the picture when about 93% of the original has arrived, which hides part of the making time.
The presets (Instant to Quality) mostly change how early it starts.

#### Measured per model (ms)

"First made out" is the time from the whole original arriving to the first made picture on screen. Below zero means it was out before the original had fully arrived.

| Model / preset | Make | First made out | Shown | Rest | Total |
|---|---|---|---|---|---|
| VFG 2x Instant | 3.7 | 0.1 | 16.7 | 4.3 | **21.1** |
| VFG 2x Fast | 4.0 | 4.5 | 16.7 | 2.4 | **23.6** |
| VFG 2x Balanced | 3.9 | 6.5 | 16.7 | 2.3 | **25.5** |
| VFG 2x Quality | 3.6 | 6.1 | 16.7 | 2.1 | **24.9** |
| VFG 4x Fast | 16.3* | 6.8 | 25 | 1.7 | **33.5** |
| VFG 4x Balanced | 11.7* | 6.2 | 25 | 1.6 | **32.8** |
| VFG 4x Balanced + DLSS 5 | 11.6* | 9.8 | 25 | 1.8 | **36.6** |
| VFG 4x Quality | 12.0* | 6.5 | 25 | 1.6 | **33.1** |
| DLSS FG 2x Fast | 6.4 | 4.7 | 16.7 | 2.4 | **23.8** |
| DLSS FG 2x Balanced | 5.5 | 6.8 | 16.7 | 2.5 | **26.0** |
| DLSS FG 2x Balanced + DLSS 5 | 5.4 | 10.2 | 16.7 | 2.3 | **29.2** |
| DLSS FG 3x Fast | 15.0* | 3.7 | 22.2 | 3.1 | **29.0** |
| DLSS FG 4x Fast | 19.2* | 7.6 | 25 | 1.9 | **34.5** |
| RIFE 4.6 2x Fast | 4.9 | 3.2 | 16.7 | 2.2 | **22.1** |
| FSR 3.1 2x Instant | 1.7 | −2.5 | 16.7 | 2.9 | **17.1** |

\* 3x/4x: the time for all pictures of a pair. After the first is out, the others are made while it is shown, so most of this is hidden.

- At 2x the models differ by their making time.
- The DLSS FG values include the fast scenes that VFG makes.
- Where a game often misses frames, PEUSSOK waits one frame more for a moment so it does not stutter (about +10 ms, for 4 seconds).

</details>

## What you need

- Windows 10/11 (64-bit)
- A capture card (not needed for remote play or PC game windows)
- A graphics card with DirectX 11 and Vulkan 1.2 (most current NVIDIA, AMD and Intel cards)

### GPU requirements

For a PC that runs only PEUSSOK. 60 fps means a 30 fps game shown at 60 fps; 120 fps means a 30 or 60 fps game shown at 120 fps.

| What you want | Minimum (RIFE 4.6) | Recommended (NVIDIA VFG, Medium quality) | GPU memory |
|---|---|---|---|
| 1080p, 60 fps | RX 6600 | **RTX 5050** | 4 GB or more, 8 GB recommended |
| 1080p, 120 fps | RTX 3050 Ti | **RTX 5060** | 4 GB or more, 8 GB recommended |
| 4K, 60 fps | RTX 5050 | **RTX 5060** | 8 GB or more |
| 4K, 120 fps | RTX 5060 (114 fps on average) | **RTX 5060 Ti 16 GB** | 8 GB or more |
| 4K + DLSS 5, 60 fps | RTX 5060 | **RTX 5060 Ti 16 GB** | 8 GB or more, 16 GB recommended |
| 4K + DLSS 5, 120 fps | RTX 5060 Ti 16 GB | **RTX 5070** | 12 GB or more |

- Running the game on the same PC needs a faster GPU.
- These are results from our own internal checks. Actual performance may vary from PC to PC.
- Detailed results for each GPU: [GPU table (Korean)](https://rxtiga90.github.io/spec.html)

Tested on: RTX 5080 + AVerMedia GC573 (4K), RTX 3070 (1080p, 144 Hz monitor), a cheap USB capture card (1080p 30 fps), RTX 5060 Ti 16 GB (4K, DLSS 5), RX 6600 and RTX 3050 Ti (benchmark).
If you try other capture cards or graphics cards, please share your results in [Issues](https://github.com/RXTIGA90/peussok/issues).

## Good to know

- **No picture?** Turn off HDCP in the console's settings (PS5: Settings → System → HDMI).
- **No streaming.** To stream, use a program such as OBS separately.
- When running or turning very fast, the edges of the screen can be a little blurry, vertical stripes may show at the very bottom, or icons at the edge of a map may look doubled for a moment.
- Remote play pictures are compressed, so results are a little below a capture card.
- If the graphics card cannot keep up, DLSS 5 is worked out only once every 2-6 original pictures, and fewer new pictures are made for a while. The home screen tells you.
- During monitor capture, the PEUSSOK window is hidden from other capture programs (OBS and so on), so it does not capture itself.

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

**Where the DLSS 5 file (`nvngx_dlssnr.dll`) comes from:** it is not NVIDIA's original. ShortFuse, who makes [RenoDX](https://github.com/clshortfuse/renodx), modified it so that cards older than RTX 50 can use it. It has no NVIDIA signature and is not endorsed by NVIDIA. The rights to the file belong to NVIDIA, so it is not covered by PEUSSOK's GPL-3.0 and no right to redistribute it is given. It is only in the installer and the portable zip, not in the source.

NVIDIA, GeForce, DLSS and G-SYNC are trademarks of NVIDIA Corporation; AMD and FidelityFX are trademarks of AMD.
A personal project, not related to or endorsed by NVIDIA, AMD or any capture card maker.

Code contributions (PRs) are not taken for now. Bug reports and feedback are very welcome in [Issues](https://github.com/RXTIGA90/peussok/issues).

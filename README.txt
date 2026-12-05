PEUSSOK 1.1.0

PEUSSOK shows your capture card's console picture more smoothly: it makes new frames between the original ones,
so a 30 fps game looks like 60 fps or more. No streaming or recording program is needed.
Guide (bottom left) walks you through the window.

Getting started
1. Connect console -> capture card -> PC and switch the console on.
2. Close other programs that use the capture card.
3. Run PEUSSOK. If there is no picture, choose the card in the Input tab.
4. Click the circle on Home to switch frame generation on, then Start full screen.

Home: the circle (on/off), four presets (Instant, Fast, Balanced = recommended, Quality), model (use the one marked
Best here; NVIDIA VFG's files are included), multiplier (2x makes 30 fps into 60), DLSS 5,
and Find the best settings for this PC.
Tabs: Generation, Quality, Display (sync, G-SYNC/FreeSync, HDR, on-screen fps), Input, Sound, Record, Data, Theme,
Benchmark, Settings.
Choosing a model puts in its recommended settings (latency preset, start early, protections); your changes are kept per model.
Screen capture (like OBS): in the Input tab set Input type to Window (or Monitor) and pick the remote play window (PXPlay, PS Remote Play) or a PC game; then go full screen as usual. PEUSSOK's own window is left out of the capture, so other capture programs do not see it either. The PC's sound is used for recordings only.
Over the game (PC games): run the game borderless, take its window in the Input tab and switch on Show over the game (or Ctrl+Alt+O). The made picture lies over the game; mouse and keys still go to the game.
Recording: the record button beside full screen, or Ctrl+Alt+R. Saves what you see, with sound, as MP4 in Videos\Peussok. Pause and resume in the same file (Ctrl+Alt+P).
DLSS 5: needs an RTX 30 or newer and a current NVIDIA driver; its NVIDIA file is included.

Keys: F11 / Alt+Enter / double click full screen, Esc close or leave full screen, F1 or right click settings,
Ctrl+Alt+G generation on/off (any window), G the same in this window, Ctrl+Alt+R record, Ctrl+Alt+P pause/resume recording, Ctrl+Alt+O show over the game on/off, M mute, Up/Down volume.
For the lowest latency: full screen, variable refresh (G-SYNC/FreeSync) on, the Instant preset.
G-SYNC follows the pictures only in full screen with nothing over PEUSSOK; the latency overlay shows "G-SYNC", "direct" or "composed".
Console HDR on: switch on Console HDR input in the Display tab (10-bit capture, smoother gradients).
No picture: choose the card again, close other programs using it, switch HDCP off on the console.
Needs: Windows 10/11 64 bit, a capture card (not for window or monitor capture), a graphics card with DirectX 11 and Vulkan.
Settings and log: %LOCALAPPDATA%\Peussok (portable version: the data folder beside the program).
A personal program, not related to any capture card maker.
License: GPL-3.0 with an exception (LICENSE, LICENSE-EXCEPTION.txt). Source: https://github.com/RXTIGA90/peussok
Other components: engine\THIRD_PARTY_NOTICES.txt and engine\licenses.

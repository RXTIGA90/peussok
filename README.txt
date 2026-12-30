PEUSSOK 1.2.3

PEUSSOK shows your capture card's console picture more smoothly: it makes new frames between the original ones,
so a 30 fps game looks like 60 or 120 fps. No streaming or recording program is needed.
Guide (bottom left) walks you through the window. The full manual (Korean) is 설명서.txt.

New since 1.1.1
- NVIDIA VFG quality in the Generation tab: Auto (recommended), Low, Medium, High. Auto makes Medium, and Low
  when the card keeps falling behind. High is clearer in fast motion but adds delay.
- FSR 3.1 and AMD FSR 3.1 FG: fewer broken thin patterns (railings, fences) and faster.
- When the card cannot keep up, the multiplier is no longer lowered behind your back: "Generation too slow" is shown instead.
- See-through HUD protection (trial): keeps lines of see-through minimaps and panels in place.
- The Generation tab is ordered by importance: on, model, multiplier, the model's quality, latency, protection.
- With two graphics cards or more you can choose the one that makes the frames (Input tab, Card for frame generation).

Getting started
1. Connect console -> capture card -> PC and switch the console on.
2. Close other programs that use the capture card.
3. Run PEUSSOK. If there is no picture, choose the card in the Input tab.
4. Click the circle on Home to switch frame generation on, then Start full screen.

Home: the circle (on/off), four presets (Instant, Fast, Balanced = recommended, Quality), frame rhythm, model,
multiplier (2x makes 30 fps into 60), DLSS 5, and Find the best settings for this PC.
Tabs: Generation, Quality, Display (sync, G-SYNC/FreeSync, HDR, numbers over the game), Input (card, format, graphics card), Sound, Record, Data, Theme,
Benchmark, Settings. Choosing a model puts in its recommended settings; your changes are kept per model.
Screen capture: in the Input tab set Input type to Window (or Monitor) and pick the remote play window or a PC game.
Over the game (PC games): run the game borderless, take its window in the Input tab and switch on Show over the game (Ctrl+Alt+O).
Recording: the record button beside full screen, or Ctrl+Alt+R. Saves what you see, with sound, as MP4 in Videos\Peussok.
DLSS 5: needs an RTX 30 or newer and a current NVIDIA driver; the file it needs is included.
That file is NVIDIA's, changed by ShortFuse (RenoDX) for older RTX cards; it has no NVIDIA signature. See licenses\NOTICE-NVIDIA-DLSS5.txt.
Its look, speed and flicker settings are under Show DLSS 5 details in the Quality tab.
"Generation too slow": lower the multiplier, switch DLSS 5 off or set its processing size to Fast.

Keys: F11 / Alt+Enter / double click full screen, Esc close or leave full screen, F1 or right click settings,
Ctrl+Alt+G generation on/off (any window), G the same in this window, Ctrl+Alt+R record, Ctrl+Alt+P pause/resume recording,
Ctrl+Alt+O show over the game on/off, M mute, Up/Down volume.
For the lowest latency: full screen, variable refresh (G-SYNC/FreeSync) on, the Instant preset.
Console HDR on: switch on Console HDR input in the Input tab.
No picture: choose the card again, close other programs using it, switch HDCP off on the console.
Needs: Windows 10/11 64 bit, a capture card (not for window or monitor capture), a graphics card with DirectX 11 and Vulkan.
Settings and log: %LOCALAPPDATA%\Peussok (portable version: the data folder beside the program).
Installed to: C:\Program Files\Peussok (you can choose another folder; Windows asks for permission once).
Uninstalling removes only the files PEUSSOK installed; recordings and your own files stay.
Download only from https://github.com/RXTIGA90/peussok : a copy from elsewhere may have been changed.
A personal program, not related to any capture card maker.
License: GPL-3.0 with an exception (LICENSE, LICENSE-EXCEPTION.txt). Source: https://github.com/RXTIGA90/peussok
Other components: engine\THIRD_PARTY_NOTICES.txt and engine\licenses.

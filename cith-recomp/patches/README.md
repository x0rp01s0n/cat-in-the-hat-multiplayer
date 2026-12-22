# Recomp toolkit patches

The build driver applies these patches to its private DirectXbox-Recomp
checkout at `5f877c0fa584a2818b32e386828ae1552e14bb4a`.

## Runtime labels

`recomp-toolkit-zz-runtime-labels.patch` keeps window captions, graphics
metadata and startup diagnostics distinct from the original platform. The
patch changes display strings only, not the SDK symbols or guest formats.

## Vulkan logging

`recomp-toolkit-vulkan-no-verbose-trace.patch` removes the per-operation Vulkan
trace. Its signed counter advanced even when tracing was disabled and could
overflow in a long session. Vulkan errors and other diagnostics are unchanged.

## XMV playback
The upstream Xbox movie (XMV) decoder already supports FFmpeg on POSIX, but
the playback entry points were stubs outside Windows. This patch makes the
existing player use the runtime's monotonic clock and host path translation.
On Linux it uses SDL audio and the existing Vulkan movie overlay. Bind the
PAL XMV APIs in the generated HLE symbols map and build with the matching
FFmpeg headers and runtime libraries. On Linux with system FFmpeg under
`/usr`, configure with `-DXBOXRECOMP_FFMPEG_DIR=/usr`.

Verified on Linux x86-64: the stock `vug.xmv` reached EOF after all 174
decoded pictures, its changing frames appeared in Vulkan readback, and
stock `universal.xmv` started without skipping. The test recorded SDL audio
queue activity with the dummy driver, not audible output.

The same code uses the existing POSIX runtime and SDL audio on macOS; no new
Apple-specific API is required by this patch. macOS playback is untested.

## DirectSound stream formats

`recomp-toolkit-dsound-stream-format.patch` updates the host stream and its packet
clock after the game's own `CDirectSoundStream_SetFormat` succeeds. Cat's
XACT engine creates streams as stereo at 48 kHz, then sets each wave's actual
format. The runtime previously kept the creation format, so it played mono
speech samples as alternating stereo channels at the wrong rate. Repeating
the same format does not flush the stream. Xbox movies use a separate path.

Verified on Linux x86-64 with the original PAL game. The same House dialogue
(`QuinnHubSpeech.xwb`, zero-based entry 8) matched its original mono 16-bit,
44,100 Hz samples in the patched SDL mix. Before the fix the two-channel
48,000 Hz interpretation consumed the mono samples at 96,000 samples/s.
That reduced the 136,844-byte line from 1.552 seconds to 0.713 seconds.
Three independent sections matched the corresponding playback rate in both
digital captures. The stock front-end music, which is already stereo, also
submitted at its original 44,100 Hz instead of 48,000 Hz. This verifies
sample playback in a captured SDL mix; no subjective comparison or
Windows/macOS playback test was performed.

In Grandfather Clock, all five instances of the stock `Tornado_loop2`
ambience went from roughly 0.70 seconds per repeat to a measured median of
1.54 seconds with the corrected mono 44,100 Hz format, close to the source
clip's 1.53 seconds. File reads of the same stock PCM packets were matched
to the stream submission timestamps. This check did not identify the
separately reported bell or click.

`recomp-toolkit-dsound-stream-mixbins.patch` also observes the stream routing and
per-bin volumes accepted by the original DirectSound methods. The two public
PAL stream entry points are tail jumps, so the lifter hooks their named
implementations instead. It uses the existing host mixer and does not change
the sound data, repeat flags, or stream timing.

In Grandfather Clock, the game submits five voices using the same tornado
wave and plays the separate clock gear loop. Observing only the bins removes
the unintended dry stereo path, but leaves other intended routes missing:
the game also assigns streams to intermediate mix-in buffers. The clock
gear loop disappeared from a captured stereo mix even though the game was
still submitting its PCM. A test reconnecting the intermediate buffers
without the original positional levels restored that loop but overloaded
the mixer; that routing-only change was not adopted.

`recomp-toolkit-dsound-xact-voice-routing.patch` reconnects those intermediate
buffers and preserves the 3D levels computed by the original Xbox audio code.
It mirrors the levels accepted by `Set3DVoiceData` / `Use3DVoiceData`, applies
the source's direct-path attenuation before the intermediate buffer, and uses
the buffer's per-speaker levels for the host downmix. It does not mute any cue
by name or adjust the global volume. For example, five Clock tornado sources
are sent through five distinct mix-in buffers, with the original code applying
roughly 4 to 11 dB of distance attenuation to the sources in the opening area.

A Linux PAL capture matches the original gear sample at 2.203-second
intervals; that sample was absent before reconnecting the intermediate buffers.
Across about 25 seconds of Clock gameplay, the corrected mix peaked at
-0.2 dBFS with no samples exceeding full scale before the limiter. The
routing-only test peaked at +10.8 dBFS. The camera checkpoint and crate
effects were not triggered in this comparison.

Longer play exposed a separate native-mixer lifetime bug: released mix-ins
retained slots and could leak their old settings into a new voice at the same
guest address. The PAL public Release wrapper and an XACT child dropping its
last reference to a routing buffer both reach the same internal buffer
Release method. The patch retires the mix-in there on final Release and does
not read its guest settings while the release is in progress. The
Linux SDL regression creates and removes 64 distinct keys, then reuses one
address at a new level with old PCM still queued. Both levels are preserved
in the capture; without removal the registry cannot accept that route.
In a native Clock trace, the internal hook also retired two former cuckoo
mix-ins that the public-only hook had continued reading after their release.
This verifies the lifetime fix, not the cue levels at every player position.

Short effects can finish queuing before the periodic mix-in refresh. A
Clock capture showed the first 137 ms bark voice submitted before its
destination had speaker levels. The patch publishes the current destination
before submitting its PCM, using the same volume and position as the periodic
refresh rather than adding an effect-specific boost.

## Original spatial filters on SDL

The XACT voice-routing patch also carries the Xbox per-ear filters
selected by the original audio code into SDL's mono XACT mix-ins. It uses
the 31 taps and interaural delay already uploaded to the emulated MCPX;
ordinary stereo voices, the center bin and reverb sends are unchanged.
The host bounds the FIR gain for both ears together so the filter cannot
amplify the float mix or erase the difference between the ears.

At the entrance of Grandfather Clock, the original game starts two gear
loops. The old SDL mix renders them centered; the new mix preserves their
separate Xbox delays and renders their strongest gear band audibly off
center. These captures test the opening position on Linux, not a match
to the audio level at every position or on every Xbox output mode.

The original menu assigns the gear loop to Sound Effects, not Music or
Voice. In a separate Linux run, setting Sound Effects to zero, selecting
Return with the confirm input in both menus and continuing the level took
both loops from -2.47 to -64 dB before voice headroom. Leaving Sound
Options with Cancel restored -2.47 dB instead.

## SDL mixing headroom

`sdl/postmix-headroom.patch` lets the bundled SDL deliver the unclipped float
sum of the voices to the runtime's existing postmix limiter. Previously SDL
clipped after every voice, so later voices could not cancel peaks correctly.
It leaves mixing without a postmix callback, the public `SDL_MixAudio` API,
and the final device mix unchanged. The build applies this only to bundled
SDL; `--system-sdl` does not install this patch.

On Linux, three SDL streams mixed at `0.8`, `0.8`, and `-0.7` reached the
postmix callback at `0.3` before the patch and `0.9` after it. Three `0.8`
streams reached the callback at `1.0` and `2.4`, respectively. This verifies
the clip before the limiter, not the in-game dog bark or the Clock loop.

```sh
cc -std=c11 -Iout/toolkit/third_party/SDL/include tests/check_sdl_postmix_headroom.c \
  out/native/xboxrecomp/third_party/SDL/libSDL3.a -lm -ldl -pthread -o /tmp/cith-sdl-headroom
/tmp/cith-sdl-headroom 900 -0.7
/tmp/cith-sdl-headroom 2400 0.8
```

## Original title cache formatting

Apply `recomp-toolkit-format-title-cache.patch` independently to the same pinned
checkout. When a title successfully writes a valid FATX superblock to offset
zero of a directly opened cache partition (3-5), the runtime also resets the
host `Cache/<title id>` directory backing that partition. The original PAL
game formats its utility drive at boot and then creates `Z:\Hub.xwb` with
`FILE_CREATE`; without the reset, a second launch finds a stale file and the
game reports a disc error. This patch does not change file disposition or
clear any Xbox save data. A symlink or Windows reparse point in place of the
`Cache` directory is refused instead of following it for the deletion.

Verified on Linux with the same PAL profile that had failed without the patch:
the stock formatter removed a stale `Hub.xwb`, the game recreated and reopened
the full bank, and the House loaded. The Windows x86-64 build links; Windows
playback and macOS are not covered by this cache verification.

The focused runtime test exercises the guest file bridge, including repeated
formats, preservation of T:, U:, E: save bytes and another title's cache,
and rejection of a redirected cache directory on POSIX. From a standalone
toolkit build, run:

```sh
cmake --build build --target kernel_cache_format_test
ctest --test-dir build -R '^kernel_cache_format$' --output-on-failure
```

## SDL keyboard layout

`recomp-toolkit-sdl-keyboard-layout.patch` makes non-Windows SDL builds resolve
letter bindings against the active keyboard layout. For example, the key
labeled Z maps to Xbox A on both QWERTY and QWERTZ. The main SDL thread
refreshes the mappings on startup, focus changes and layout changes; guest
threads read the cached mappings. The mapping retains the old fallback when
no unmodified SDL key is available. Both Enter keys now act as Xbox Start.
Windows key mapping and controller bindings are unchanged.

Desktop menu clicks can be mapped to either the centered 4:3 UI or to the
edge-anchored House controls using the shape of the last presented frame.
Level dialogue gets a separate raw key-press counter that excludes Up, so
the stock previous-page control does not also advance. The title screen
keeps its existing any-key behavior.

Verified under a private Xwayland display with physical keycodes: changing
US to German QWERTZ and back while the process was running made Xbox A follow
the Z label, not its original physical position. Normal and keypad Enter
both reached Xbox Start, and releases returned the buttons to neutral. The
same input delivery also passed natively on private Wayland with a US keymap.
The compiled PAL game accepted Enter, Space and Z through the menus and
loaded the House from New Game in that session.

## Loading clouds and Plant particles

`recomp-toolkit-pal-upload-abgr.patch` converts Xbox format `0x3C` from ABGR
bytes to the RGBA bytes expected by the host uploader. It keeps the original
shaders.

## PAL heat haze
The texture converter and pixel-shader generator preserve the original
displacement matrix and unsigned source texture used by Cat PAL.

## PAL menu text and loading gradient

`recomp-toolkit-pal-fixed-function-diffuse.patch` uses the current Xbox vertex
RGB when a fixed-function draw does not supply a diffuse vertex stream.
It retains the existing alpha fallback on this path so the loading label
stays readable; the stock PAL game supplies an alpha byte of `1` for it.
The original menu submits separate dark shadow and colored text quads. The
renderer previously made both draws white before applying the glyph texture.
Two stock PAL menu replays on Linux Vulkan each changed 8,082 pixels, all
within the four text labels. The original pink facade was not changed.

`recomp-toolkit-pal-untextured-modulate2x.patch` preserves the first fixed-function
stage's requested `MODULATE2X` with an unbound white texture, for
pre-transformed overlays and world geometry alike (see [Plant rain](#plant-rain)). The stock loading
quad doubles both its RGB and alpha; skipping that stage left a half-alpha
gradient over black. In a Linux Vulkan replay, a top pixel changed from
`(49, 3, 64)` to `(194, 12, 254)`. Skipping the original draw left that pixel
black. A separate House frame replays identically with or without this patch.

## Plant rain

The Plant (PAL level 3) rain is six `DrawVerticesUP` line lists per frame,
100 lines each, with FVF `XYZ | DIFFUSE`. Every vertex is `0x10A0A0A0`, and
the lines blend with `SRCALPHA` / `INVSRCALPHA`, depth test on and depth
writes off. Stage 0 asks for `MODULATE2X(DIFFUSE, TEXTURE)` on both color and
alpha, with no texture bound. The guest line width is 1.0. Edge and line
antialiasing are off. The host lost the rain in two ways:

- The modulate2x patch above kept stage 0 only for pre-transformed draws.
  The world-space rain fell back to the disabled-stage path and was drawn
  grey (`A0`) at alpha 16/255, not white at 32/255. It now covers every
  fixed-function stage 0 `MODULATE2X` with no texture bound, transformed or
  not. That matches Cxbx-Reloaded, which reads an unbound fixed-function
  texture as white. xemu's `PS_TEXTUREMODES_NONE` value of `(0, 0, 0, 1)`
  would draw black streaks, which the Xbox picture does not show.
- `recomp-toolkit-zzzzzzzzzzzzzz-line-width.patch` draws lines as wide as
  the render target's scale down its height. The NV2A line is one guest
  pixel. With the default 1080 preset, Vulkan's fixed 1-pixel line covered
  only 1/2.25 of that. Vulkan pipelines for lines and wireframe fill take
  this width from the rasterizer state when the device has `wideLines`.
  D3D11 has no wide lines and stays at one pixel. It is the Windows default
  backend, so the width part does not apply there unless
  `RECOMP_D3D8_BACKEND=vulkan` is set.

The check replays a stock Plant frame captured on Linux Vulkan
(`RECOMP_D3D8_CAPTURE`) with the same frame's six rain draws dropped
(`--skip-draw 150-155`). The frame's light from the rain, box-filtered to
640x480, averages:

| Renderer                     | Scale 1 | Scale 3 |
|------------------------------|---------|---------|
| Before                       | 0.132   | 0.044   |
| Stage 0 fix only             | 0.560   | 0.186   |
| Stage 0 fix and line width   | 0.560   | 0.558   |

The values are luminance levels per pixel. With both changes, the
supersampled rain matches the native 480-line frame. Without the rain draws,
old and new renderers are pixel-identical at both scales; no other draw in
the frame matches the widened condition. Over the dark Plant cave, streak
peaks were +7.7 before the fix, +17.3 after it and +15.2 in a user-provided
Xbox video frame (480-line window, video blur not modeled).

The extra raster state is keyed per target, so smaller render targets keep
one-pixel lines. The guest `D3DRS_LINEWIDTH` state is still not forwarded;
Cat draws its rain at 1.0. Other levels were not replayed.

## PAL point-filtered character shadows

`recomp-toolkit-pal-shadow-sampler.patch` makes point-filtered depth maps use
the bound stage sampler before the existing depth comparison. The Grandfather
Clock receiver requests point filtering and a white border on both axes;
forcing four clamped texel loads could extend a dark edge beyond the map.
The existing linear-filter path is unchanged.

Verified with an isolated Linux Vulkan capture and replay of stock PAL
Grandfather Clock. The recorded receiver used the original `shadow.xpu`,
a 256x256 linear D24S8 map and the expected sampler settings. Both versions
replayed all 90 draws without errors; the changed pixels were confined to
that receiver's carpet region. Keeping point sampling but forcing clamp
produced a byte-identical image to the old renderer, isolating the border
as the cause in this frame. The reported screenshot was not replayed.
The original game capture is private and is not included.

## PAL filtered shadow borders

`recomp-toolkit-pal-shadow-tap-border.patch` also honors the requested U/V
border modes in the four-tap shadow comparison. It uses the border depth for
each out-of-range tap before interpolating, without changing point sampling
or the fallback for other address modes.

At the middle wrench in Grandfather's Clock, moving models sample the
previous frame's shadow map. With the shield out, the caster crossed the
map edge and clamping projected its edge texels far beyond the map. A Linux
Vulkan replay preserving the prior frame's depth map removed the extended
stripe on the wrench in two captures while retaining the shadow below the
Cat. Forcing the wrench sampler back to clamp recreated the original replay
pixel for pixel. The captures are private and are not included.

## PAL geometry at the camera plane

`recomp-toolkit-pal-eye-plane-clip.patch` preserves homogeneous position
when the console vertex shader uses a clamped reciprocal at `w = 0`.
The old all-zero position could stretch an otherwise off-screen triangle
across the image. Ordinary 2D draws that leave `w` unset keep their fallback.

Reproduced on the second Grandfather's Clock gateway by releasing movement
as the screen begins to fade. A Linux Vulkan replay isolated the stripe to
one static scene draw. The same draw has identical vertices and indices in
good and bad frames; a small camera matrix change brings one vertex exactly
to `w = 0`. Replaying two affected frames with the patch removes the stripe
without skipping the draw, and the clean control remains pixel-identical.
This is separate from the character-shadow sampler fix above.

## PAL texture binding order

`recomp-toolkit-d3d8-texture-order.patch` queues texture binds emitted directly
by the Xbox API at their own push-buffer positions, rather than at the next
vertex-buffer setup. The push-buffer walker still applies texture state
when the host replaces the guest geometry submission.

In a captured Grandfather Clock frame, the correct heart texture was bound
and then overwritten by an unrelated cyan texture immediately before the
HUD draw. The patch changes binding order, not original textures or palettes.
Replaying that same frame with the original indexed heart and its matching
palette restored the full red heart without changing the life counter.

## PAL push-buffer synchronization

`recomp-toolkit-pal-push-walk-lock.patch` keeps the texture ordering above
enabled. During the Clock load, shader creation on the loader can enter
the push-buffer walker at the same time as the renderer. The recursion
guard was thread-local, but both walkers shared the cursor and the bind
queues. One could drain the texture queue after the other found a match,
causing the unsigned count to underflow when the latter removed the entry.
The same unsynchronized queue code predates the filtered shadow fix.

The host now serializes a complete walk with texture and state queue
producers using the existing deferred renderer's recursive lock. It takes
the lock once per walk, not per command, and does not hold it across the
original game calls. A contended acquisition temporarily releases the
guest lock so a renderer returning from a GPU wait can restore it.
No texture-order or shadow override is required.

On Linux x86-64, a private two-client build passed three direct Clock loads
with normal texture walking, including one run with the guest lock enabled
as it is by default on ARM. The prior shadow build had crashed twice in the
same test. A replay linked against the new renderer matched the corrected
wrench frame pixel for pixel. This does not replace testing on ARM or macOS.

## PAL split push-buffer groups

`recomp-toolkit-pal-push-walk-split-group.patch` closes a raw draw group
when the walker sees its Begin in a normal walk and its End in a skip walk.
The stock PAL DrawVerticesUP publishes its cursor after Begin and again
between vertex chunks, before writing End. Another thread can walk that
partial buffer; the replacing draw then skips its own remaining geometry.
Previously that also skipped the closing marker, leaving later current
vertex attributes in the open group instead of passing them to the host.
This can turn both layers of menu text bright yellow, but does not involve
the world-shadow shader.

The skip walk now discards the partial array and inline batches without
submitting duplicate geometry. Cursor resync discards raw batches too.
An explicit wrapped End still submits its own inline vertices, even if
Begin was inlined. A deterministic test split an actual push-buffer
packet sequence across the two walks: the old code lost both subsequent
color writes; the fixed code forwarded both, kept texture binds ordered,
and drew the next complete batch once.

## PAL texture lookup after level re-entry

`recomp-toolkit-pal-texture-live-object.patch` checks the current guest
resource type before selecting a cached texture by its push-buffer Data
and Format. A released descriptor can still match those fields after its
Common word is cleared. Selecting it blocked the existing fallback from
the packet and could bind a white placeholder instead of the pickup image.

The check applies to both the ordinary lookup and the linear-pitch lookup.
Live textures and surfaces remain eligible, and the fallback still uses the
same format and pitch rules. A Boiler room 0 capture after re-entry showed
the white texture on the Magic pickup draws; replaying those same draws with
the original pickup texture restored the round sprites. In a private Linux
Co-op run with the patch, both players' re-entry captures bound the original
64x64 C_MAGIC texture again.

## PAL widescreen projection registers

`recomp-toolkit-pal-widescreen-projection.patch` lets the vertex translator prefer a
named projection column used in the dot product that writes clip X. The title
declares c96 (static geometry), c54 (skinned geometry) and c102 (particles).
Register reads alone could select c96 in a program that instead uses c96 for
bone or particle math. With the wrong matrix selected, the renderer could
squeeze 3D geometry into the centered 4:3 UI area. This patch changes neither
guest constants nor the normal 4:3 output.

## PAL Washer texture stages

`recomp-toolkit-pal-texture-mode-adjust.patch` forwards the original Xbox shader's
texture-mode adjustment flag. When that flag is set, a projected 2D stage
with no texture bound uses mode NONE for that draw, as in the PAL title's
original Direct3D code. The RGB contribution is zero, not the host's white
placeholder. This leaves real texture bindings and other modes unchanged.

The normal Washer entrance (PAL level 27, `WASHER.WAD`) kept a half-strength
lightmap constant after unbinding the second texture. With the white
placeholder, the next wall, machinery and floor draws saturated to white.
At the stock entrance on Linux Vulkan, the fix restored those surfaces in
the opening and during play. Replaying the same captured frame with only the
adjustment flag removed raised the near-white pixel share from 0.01% to
76.55%. The House introduction and the start of Grandfather Clock also
rendered in the fixed build.

A local PAL Co-op pair on Linux Vulkan also rendered the stock Washer
entrance correctly, for both host and guest. Rebuild the base Recomp
install before relinking Co-op: the Co-op relink reuses that install's native
renderer library and does not apply or compile toolkit patches. Washer bonus
and Xbox hardware were not tested.

## First-launch window

`recomp-toolkit-host-startup-window.patch` lets the title open the SDL game window
before it needs a gameplay renderer. The first-launch language screen uses
that window; when the Xbox renderer takes over, the host attaches its normal
window callbacks and reports the drawable size. No new window is needed on
Linux or macOS. Windows uses an SDL startup screen before the existing Win32
game window. The language is chosen before the original title loads its assets.

## Menu right-click input

`recomp-toolkit-zzzzzzzzzzzzzzzz-menu-right-click.patch` adds an
`on_right_click` host window callback and `recomp_menu_take_right_click()` on
both SDL and Win32 backends (cleared on focus loss and resize), used for the
host right-click kick menu in Multiplayer lobbies and right-click back in the
Gallery.

## APU MMIO instruction decoder (Windows)

`recomp-toolkit-zzzzzzzzzzzzzzzzz-apu-mmio-decode.patch` switches
`apu_decode_and_handle()` in `src/apu/apu_mmio_hook.c` to the shared
`mmio_emulate()` decoder in `src/platform/mmio_decode.h`. Zig/Clang 19 emits
`F7 /0` (`test dword ptr [mem], imm32`) when polling APU registers at
`0xFE802000`; the old inline decoder did not handle `F6`/`F7` and crashed on
launch with `0xC0000005`.

## Open fishbowl artifact

The Grandfather Clock fishbowl is drawn in two blended passes. The first
uses `LESS` with depth writes, the second `LEQUAL` without writes; the
original guest state matches the native Vulkan capture. Two glass shells
cross within about two 24-bit depth steps. The stripes reproduced on
NVIDIA and Mesa. Approximating Xbox subpixel and depth rounding changed
the stripes but did not remove them. A constant depth bias also changed
the glass compositing, so no bias or removed pass was shipped.

User-provided Xbox-video frames also show bands and streaks at the rim and
inside the bowl. Their capture path is unverified. A useful comparison
matches camera, animation frame and output resolution before treating the
presence or apparent strength of the bands as a port regression.

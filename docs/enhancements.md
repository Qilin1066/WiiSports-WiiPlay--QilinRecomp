# Enhancements: a wider picture, pictures between frames, and AMD FSR 3

Ported from the two GameCube siblings, Mario Kart: Double Dash (`mkdd/src/hud.cpp`, `enhance.cpp`, `interp.cpp`; its `docs/enhancements.md`) and Billy Hatcher (`billyhatcher/src/hud.cpp`, `interp.cpp`). The mechanisms are the shared runtime's; what is particular to a game (hooks, matrix-load sites) is in its description (`rp/games/<id>.cpp`, `docs/runtime.md`).

## Draw distance

The **Draw distance** option under **Display** scales the camera's far clip plane from 1× to 16× in the USA builds of Wii Play, Wii Sports and Wii Sports Resort.

## A. The wider picture

### What the games do themselves

The games support 16:9: they ask the console (`SCGetAspectRatio`, answered by `sc.cpp` from `[console] widescreen`) and lay out their 2D and set their cameras for it; the frame stays 640 wide in the EFB and the TV stretches it. So 16:9 is the console's setting, unchanged: `[console] widescreen = true` (the default) and the picture is shown at 16:9.

### Wider than 16:9 (`[display] aspect`, `hud`)

`aspect` is `console` (the default: the console's own shape), `auto` (the window's or screen's shape) or any width:height from 4:3 to 4:1. Wider than the console's own shape, with the widening w (21:9 on 16:9 is 4/3; 32:9 is 2):

- **Which frames.** A frame is shown wide when it holds a scene: perspective drawing whose viewports, each at least two fifths of the frame both ways, reach across nine tenths of it (`hud.cpp`, `has_scene`, Billy Hatcher's rule). Any other frame (menus drawn flat, movies) is shown at the console's shape, untouched. The shape travels with the frame (`gx::Frame::widening`), and the display shows each frame buffer at the shape of the frame copied to it.
- **The cameras (Hor+).** The game is left alone and the widening is the GPU's: in a wide frame each draw through a camera's view of the scene (a perspective projection, its viewport two fifths of the frame both ways or more) gets a copy of its state with the projection's first row times 1/w. The EFB holds w times as much across and the display stretches it back.
- **The flat parts (the HUD).** Whatever is drawn flat (an orthographic projection) would be stretched by w. Mario Kart's and Billy Hatcher's flat squeeze: each flat draw that doesn't fill its view is squeezed by 1/w about an anchor (`edges`: the nearer side of its view in the outer thirds, the middle in the middle third or when it reaches the middle; `middle`: the view's middle; `stretched`: left alone). Draws on one line move together, and a pane's clip goes with it.

- **The HUD moved in from the edges** (`[display] hud_placement = custom`, `hud_inset_x`, `hud_inset_y`: 0 to 25 percent; the menu's *HUD placement*, after Simpsons Road Rage's). On every frame that holds a scene, at the console's own shape too, each flat part that sits at a side of its view (its centre in the outer third, not reaching the middle: the `edges` rule's test) is moved towards the middle by `hud_inset_x` percent of the view's width, and one also in the top or bottom third of the view down or up by `hud_inset_y` percent of its height; the middle third, full-width draws, marks that follow the 3D and work areas a texture copy reads back stay. The move is a translation added to the same per-draw copy of the projection the squeeze makes (`hud.cpp`, `inset_of`), so a part is first placed for the wider picture and then moved in; a pane's clip moves with it. `original` (the default) does nothing. Checked without the game (`rp_enhance_test`: the rule, and parts moved through the recorder at 1x and 2x).

What this can't do on its own:

- **Culling.** A game still decides what to draw by its own cameras, at the console's shape, so something just outside the 16:9 picture may be missing at the sides of a wider one. Widening what a game culls by is a hook in its description (`Program::hooks`).
- **Flat drawing that follows the 3D** (a mark or a name over a player) would be squeezed toward a side; `hud::set_follows_world` is there for one.
- **Render targets.** A camera drawing into a full-size viewport only to be copied to a texture would be widened too.

`rp_enhance_test` records scenes through the real recorder from GX register writes, each at the console's shape and widened (21:9, 32:9, 16:9 on 4:3), and checks the camera's projection and every flat draw's span.

## B. Pictures between frames (`[display] frame_rate`)

### The frame timing

The runtime runs the retrace at 60 Hz (NTSC), or at the display's refresh when that is a whole multiple of 60, up to eight times (`match_retrace_to_display`, `host/pacing.hpp`), so a game drawing once per retrace makes 60 frames a second whatever the display. More pictures a second come from here, without the guest.

`frame_rate` is `original` (the default: each of the game's frames as it comes), `display` (a picture for each refresh of a display faster than 60 Hz) `unlimited` (as fast as they draw, without vsync) or `own` (`frame_rate_hz` of them, 61 to 500; with vsync no more than the display's refresh). The last three show the newest frame one tick (17 ms) later, since a picture between needs the frame after it. The setting is offered only for a game whose description has its matrix-load sites.

### How (Mario Kart's design)

- **Tags** (`mtxtag.cpp`). GX is lifted whole, so its position-matrix loader `GXLoadPosMtxImm` is made native where the game's description gives its address and the sites to tag (`Program::gx_load_pos_mtx_imm`, `matrix_sites`; the plan replaces that one function): it writes the same bytes to the pipe and tells the decoder, at the place in the stream where the load begins, who loaded it (the call site), which thing it is (a register or a word it points at, or none: loads pair by their order) and under which camera (a 4x4 or 3x4 at an address, or a 3x4 in the caller's frame). Loads from other sites are untagged and never blended.
- **Recording** (`recorder.cpp`, `gpu.cpp`, `gx.hpp`): each frame keeps its matrix loads (tag, id, slot, view, the matrix), its views (with the perspective projection that reaches farthest under each), and for each state which load each slot holds.
- **Pairing and blending** (`interp.cpp`): loads pair by tag, id, slot and view, the n-th with the n-th. Each matrix is split into view and model; views are blended as rigid motions (slerp, the eye linearly), models as rotation, scale and translation apart (a sheared one as a rotation and a stretch, `interp::Motion`); normal matrices, lights and a view's own projection follow. What has no partner keeps its place in the world under the blended camera; a camera that cuts, a model that jumps, flat drawing and anything untagged are drawn as the newer frame has them.
- **Drawing** (`renderer.cpp`): `render_held` draws each frame as ever and keeps it with the one before; `render_between(phase)` draws the newer frame's draws again, with the blended states, into an EFB of its own, starting from what the frame started from. Texture copies inside the frame aren't made again (the frame's own are sampled).
- **Pacing** (`main.cpp`): one picture a pass, at the phase of the moment it will be seen (the next vblank with vsync, else a clock at the display's rate), with whole-multiple displays (120, 240 Hz) stepping in even fractions (`interp::phase`).

Unit tests: `rp_interp_test` (pairing and blending on frames made by hand) and `rp_render_test`'s between-frames cases, through the real renderer.

Notes:

- `RP_INTERP_LOG=<file>` lists, every 600 frames, how many loads paired, were new, were miscounted or untagged, and the tags that pair worst; something that steps at 60 Hz between smooth pictures is a load that didn't pair.
- Effects drawn from a texture copy of the frame (a flash, a blur) step at 60 Hz, since copies aren't made again.
- The added tick of latency: the game's own timing is unchanged, only what is seen comes a frame later; `original` stays the default.

## C. AMD FSR 3 (`[display] fsr3`, `fsr3_frame_generation`)

AMD FidelityFX Super Resolution 3.1.6's temporal upscaler and frame generation (AMD FidelityFX SDK v2.4.0, MIT, `third_party/fsr3`) on the 3D scene, in MSAA's place: `fsr3 = native` smooths the scene over frames at the internal resolution, `quality`, `balanced` and `performance` draw it 1.5, 1.7 and 2 times smaller and make it whole. Off by default; with it off nothing is drawn differently.

- **Where it's offered.** Only where FSR 3 is given at least twice the console's EFB (640x528): `internal_scale` 2 or more for native, 3 for quality, 4 for balanced and performance (`fsr3_allowed`). The menu greys a mode below that with the scale to raise to; a mode set in the file at a lower scale is off, and MSAA is the anti-aliasing as before. While FSR 3 runs, MSAA is off.
- **Host side** (`host/src/fsr3/`): AMD's upscaler (`fsr3_upscale.cpp`) and frame generation (`fsr3_fg.cpp`) host logic on the renderer's Vulkan, running the SDK's compute passes, compiled once with DXC by `tools/fsr3_sdk.py` (pinned files and SHA-256s) into `fsr3_upscale_spirv.inc` and `fsr3_fg_spirv.inc`. The device is made with storage images without a format where it has them (`Gpu::storage_without_format`); without, FSR 3 stays off and says so.
- **Where the scene is** (`renderer.cpp`, `find_scene`). Of a frame's runs of draws between EFB copies and pixel-format conversions, the one with the most perspective draws (a projection whose last row is 0 0 -1 0, as `interp.cpp` tells them) is the scene, from its first such draw to its last. Its draws are offset by AMD's Halton jitter, a fraction of a render pixel, and, upscaling, drawn at the render size into the EFB's top left (the EFB as it was shrunk there first). At its end, FSR 3 makes the whole EFB from it, and what follows (the HUD, the copies to textures and to the frame buffer, the effects that read them) is drawn and copied at the full internal resolution as ever; the scene's depth is scaled up over the EFB's for them.
- **The lens** from the scene's first perspective draw's projection (XF 0x1020-0x1025): GX's `z' = a z + b`, `w' = -z` give far = b / a, near = b / (a - 1) and the vertical field of view 2 atan(1 / yscale).
- **Motion.** The game's position matrices are model and view in one (the camera is in each), so the camera's motion and the boxers' are the same thing to the renderer. The frame's matrix loads are paired with the frame before's as the pictures between frames pair them (B: `interp::Blender`, at phase 0: each matrix as the frame before loaded it, the view of an unpaired one the frame before's). Every draw of the scene that tests and writes depth is drawn again (`draw_motion`, `rp/shaders/fsr3/motion.vert`, the position as `gx.vert` makes it, invariant) from both frames' states into an RG16F image, depth tested against the scene's own depth with the same viewport, jitter and scissor; `fsr3_object_motion.frag` writes the difference in render pixels. What has nothing to pair with stands still.
- **History** starts afresh on the first frame of a scene, after a frame without one, on a size change, when the frame before isn't the one just before (a frame dropped) or didn't pair, and on a camera cut.
- **Frame generation** (`fsr3_frame_generation = true`, with `frame_rate = display` or `unlimited`, B): before a frame's last copy to the frame buffer, the whole EFB (HUD and all) is copied beside the scene's FSR 3 output (without), and FSR 3's optical flow and frame interpolation make the frame halfway between the one before and this one at the EFB's size, which is then copied to a picture as the frame's own copy is (the same rectangle, filter and gamma). That is the picture between frames for phases from a quarter to three quarters; the others show the game's frame. It suits a display at twice the game's rate (120 Hz) best. Without frame generation, FSR 3's frames have no pictures between (drawing the frame again would be without FSR 3).
- `RP_FSR3_TRACE=1` logs every 60th scene: its packets, render size, jitter, lens, motion draws, pairing and resets.

Not run in the game here: built and unit-tested only (frame times, GPU time, ghosting and the validation layer weren't measured).

# Enhancements: a wider picture, and pictures between frames

Ported from the two GameCube siblings, Mario Kart: Double Dash (`mkdd/src/hud.cpp`, `enhance.cpp`, `interp.cpp`; its `docs/enhancements.md`) and Billy Hatcher (`billyhatcher/src/hud.cpp`, `interp.cpp`). The mechanisms are the shared runtime's; what is particular to a game (hooks, matrix-load sites) is in its description (`rp/games/<id>.cpp`, `docs/runtime.md`).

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

`frame_rate` is `original` (the default: each of the game's frames as it comes), `display` (a picture for each refresh of a display faster than 60 Hz) or `unlimited` (as fast as they draw, without vsync). The last two show the newest frame one tick (17 ms) later, since a picture between needs the frame after it. The setting is offered only for a game whose description has its matrix-load sites.

### How (Mario Kart's design)

- **Tags** (`mtxtag.cpp`). GX is lifted whole, so its position-matrix loader `GXLoadPosMtxImm` is made native where the game's description gives its address and the sites to tag (`Program::gx_load_pos_mtx_imm`, `matrix_sites`; the plan replaces that one function): it writes the same bytes to the pipe and tells the decoder, at the place in the stream where the load begins, who loaded it (the call site), which thing it is (a register or a word it points at, or none: loads pair by their order) and under which camera (a 4x4 or 3x4 at an address, or a 3x4 in the caller's frame). Loads from other sites are untagged and never blended.
- **Recording** (`recorder.cpp`, `gpu.cpp`, `gx.hpp`): each frame keeps its matrix loads (tag, id, slot, view, the matrix), its views (with the perspective projection that reaches farthest under each), and for each state which load each slot holds.
- **Pairing and blending** (`interp.cpp`): loads pair by tag, id, slot and view, the n-th with the n-th. Each matrix is split into view and model; views are blended as rigid motions (slerp, the eye linearly), models as rotation, scale and translation apart; normal matrices, lights and a view's own projection follow. What has no partner keeps its place in the world under the blended camera; a camera that cuts, a model that jumps, flat drawing and anything untagged are drawn as the newer frame has them.
- **Drawing** (`renderer.cpp`): `render_held` draws each frame as ever and keeps it with the one before; `render_between(phase)` draws the newer frame's draws again, with the blended states, into an EFB of its own, starting from what the frame started from. Texture copies inside the frame aren't made again (the frame's own are sampled).
- **Pacing** (`main.cpp`): one picture a pass, at the phase of the moment it will be seen (the next vblank with vsync, else a clock at the display's rate), with whole-multiple displays (120, 240 Hz) stepping in even fractions (`interp::phase`).

Unit tests: `rp_interp_test` (pairing and blending on frames made by hand) and `rp_render_test`'s between-frames cases, through the real renderer.

Notes:

- `RP_INTERP_LOG=<file>` lists, every 600 frames, how many loads paired, were new, were miscounted or untagged, and the tags that pair worst; something that steps at 60 Hz between smooth pictures is a load that didn't pair.
- Effects drawn from a texture copy of the frame (a flash, a blur) step at 60 Hz, since copies aren't made again.
- The added tick of latency: the game's own timing is unchanged, only what is seen comes a frame later; `original` stays the default.

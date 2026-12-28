# Super Mario Party Jamboree: what the game is made of

Measured on the update 2.3.0 (v458752). The other files in this folder came with the base this port started from and describe
Super Mario Bros. Wonder: they explain why the runtime does what it does, not this game.

## Engine and modules

Bezel Engine 2 with Lua 5.4, NintendoSDK 17.5.9, PhysX, and NVN for the graphics. `main`, `sdk` and `subsdk0`, plus 139
NROs in `nro/NX_Release/` that the game loads with `nn::ro`: boards (`bd01`...), minigames (`mg0122`...), menus
(`menu00`...), maps (`sd00`...). Loading one runs its constructors; unloading it runs its destructors.

## Shaders

14,497 distinct ones, inside the archives' assets (`Archive/*.nx.bea`; `tools/maxwell/extract_bezel_shaders.py`) and in
`main` (`exefs_shaders.py`). They read their textures' handles from uniform blocks far more often than from NVN's
bindings.

### Compute and drawing without a rasterizer

- Key shapes (faces) are blended by drawing a point per vertex with the rasterizer discarding everything: the vertex
  shader writes the result to a storage buffer the mesh is then drawn from (`vertex_stores_draw`, `nvn_draw.cpp`).
- Instanced meshes (the spaces of a board, plants) are culled by compute, which writes the arguments of
  `DrawElementsIndirect`. Each level of detail has a base instance (0, 128, 256) that the shader reads from the driver's
  constants, `c[0]+0x644`; it is replaced by Vulkan's own (`base_instance_loads`, `nvn_spirv_patch.cpp`).

### Arrays of textures

The lights of a scene are arrays of 32 structs in a uniform block, each with the handle of its texture. A shader picks
one with a computed index. There are four such arrays:

| Handle of element i | Texture | Shaders |
|---|---|---|
| `c[10] + 9328 + i * 112` | 2D array, depth compare (2D in 2 shaders) | 228 |
| `c[10] + 12944 + i * 128` | cube | 2 |
| `c[12] + 160 + i * 192` | cube | 1,056 |
| `c[12] + 6416 + i * 304` | 2D | 1,056 |

The translator cannot know the length of such an array, so it guesses 32 and indexes it with the handle's address / 8:
beyond the first 256 bytes of the block, that is always the last element. `index_texture_arrays`
(`nvn_spirv_arrays.cpp`) works out the base and the stride from the SPIR-V and makes the index `i`, and each draw writes
the 32 textures. `tests/shader_cache_test.cpp` checks that every array of every shader is understood.

### Depth

A pass that draws with an EQUAL depth test after a depth prepass needs an exact test (grass, bushes): the positions are
`Invariant`, so it works on desktop GPUs. `NX_EQUAL_EXACT=0` relaxes it, as the base did for Metal.

## Internal resolution

On a television the game draws the scene at 1600x900 or less (dynamic resolution) and scales it to the window's 1920x1080.
With a resolution chosen the renderer makes the images of those targets larger (`render_scale_for`, `nvn_image.cpp`), 2.4
times for 4K; the game itself is told nothing. Its dynamic resolution is turned off through a hook (`nx/hook.h`,
`games/jamboree/hooks.txt`, `resolution.cpp`). Raising the sizes inside the game was tried: the map of the moving shadows
was no longer made. `NX_NO_TARGET_SCALE=1` and `NX_NO_HOOKS=1` turn each part off, `NX_TRACE_TEXTURES=1` logs the images
made larger.

The scene (1600x900) and the interface (1920x1080) have different scales, 2.4 and 2 for 4K. The smaller targets take the
scale of the size they are a half or a quarter of, never that of the last large one made: the two 800x450 layers of the
depth of field had different scales, and for two frames of a camera change the blurred character stood beside the sharp one.

## Shadows

Moving objects and characters have a map each, a D32 array of four cascades, 853x853 on a television (1024x1024 in some
scenes); fixed shadows are in maps made once (2048x2048, not depth). The shadow resolution setting makes the cascades 2 or
4 times larger. The materials take four samples a pixel of the map apart and read that distance from the scene block
(`c4[57]` = 1/width, 1/height, width, height; 2,936 shaders use the first two, 197 all four), so it is scaled in the
shaders too (`scale_shadow_rows`, `nvn_spirv_patch.cpp`; the row is named in `games/jamboree/shadows.cpp`). With the map
alone made larger the edges show steps.

## Widescreen

The aspect ratio setting (21:9, 32:9, 48:9, and 16:10, which is higher) has two halves.

The renderer (`nvn_ultrawide.cpp`) makes the 16:9 render targets wider, with their viewports, scissors, clears and copies;
the game goes on seeing 1920x1080. A render target here has bit 3 in its flags (0xC, the window's 0xD); images from files
have 4 and one of 1920x1080 must not be touched.

The cameras and the interface are hooks (`games/jamboree/widescreen.cpp`, `hooks.txt`):

- A Bezel viewport can make the camera it draws with from the game's, for a target of another shape. The game leaves that
  off; it is turned on for cameras with the shape of the screen, perspective and orthographic. The rest have to come out
  untouched: turned on for the lights' cameras too, it gave the shadow maps another shape and the plaza a shadow of its
  own. A viewport the game itself wants adjusted is for the screen too: mg1404 shows a third of a 16:9 camera in each of
  its three views.
- So the interface keeps its size, in the middle. Where it follows the world (`LytPosFrom3DPos`, `ScreenPosFrom3DPos`) the
  position is corrected. A picture or window of 1920 units (fades, wipes, menu backgrounds) is stretched, its children not.
- A texture projected on the layout (the blurred world behind dialogs) is spread over the screen, not over 1920 units.
- What the game leaves just outside of a 16:9 screen, to slide it in later, is not drawn, except where the interface
  follows the world.
- Films keep their shape, on black.

- Four minigames with a split screen are shown in 16:9, with bars around the picture (`uw_keep_169`): mg0115, mg0122,
  mg1404 and mg1408. Their interface is laid out over the views (sights, the lines between them, a frame around the
  player's) and would stay in the middle while the views get wider. While their module is loaded the hooks draw for 16:9
  across the whole target, and the present shows it in its shape.

Seen in 21:9, 32:9 and 16:10 from the start to a turn of the first board, and the first seconds of all 112 minigames in
21:9. Some sets end before the screen does and leave black sides (mg0801, mg1001, mg1301, mg1304, mg1802).
Minigames that work out screen positions themselves are not covered (some modules
call `Camera::CalculateWorldToViewport`: menu00, menu01, mg0118, mg0802, mg1703), nor is 48:9 tried.

## Colours in the window

The game's window textures are sRGB, the swapchain is UNORM. `vkCmdBlitImage` between the two converts the values to linear
ones: with a window of the picture's own size the game was much too dark. FSR and the resampling passes read the stored
values; now the plain copy goes through them too (`resample.comp`, mode 2). Frame dumps are taken before the window, so they
never showed it: `NX_DUMP_PRESENTED=1` dumps what the window gets.

## Depth mode

The game calls `nvnDeviceSetDepthMode(1)`: clip-space z from 0 to w, as in Vulkan. Wonder leaves the default, -w to w,
which the runtime assumed for every game (`VK_EXT_depth_clip_control`). Stored depth came out as (z + 1) / 2: no moving
object cast a shadow (the map was right, the comparison never failed) and the depth of field blurred what it should focus
on. The mode is now the one the game sets (`nvn_device.cpp`, `depth_near_is_zero`).

## Stencil textures

Some passes sample a depth-stencil texture (format 0x35) through a view whose depth-stencil mode is 1, which reads the
stencil: the final pass that draws white outlines around marked objects (`6c21383fc336ddf4`, minigame mg1701), mg0913's
last rounds and the cream of mg1807. The runtime gives them a view of the stencil and declares the binding as an
unsigned integer texture (`reads_stencil`, `nvn_pipeline.h`). With the depth instead, objects turn white or striped.

## More than 60 frames per second

nn::bezel measures every frame and hands the time to the game (`bex::MainModule::GetDeltaTime`, some 3,200 calls). The
few places that ask for the length of a frame (`GetTimePerFrame`, always 1/60 s) only turn numbers of frames into seconds.
So a higher cap in the settings gives more frames at the same speed: at 60, 120 and 240 the game's clock keeps to the
real one (`NX_LOG_SPEED=1`).

PhysX is the exception, with 60 fixed updates per second: at 120, what it moves (mg1607's balls) alternated long and short
steps. When a frame is shorter than that step, the fixed update takes the frame's own time, once per frame
(`games/jamboree/frame_rate.cpp`, a hook on the engine's time step). `NX_FIXED_UPDATE=0` leaves it at 60.

A scene may also ask the engine for a fixed step, every frame counting as 1/60 s, as the 20 minigames mg14xx and mg18xx
do: they ran twice as fast at 120, and at half speed with a cap of 30. Such a scene gets the 60 frames per second it counts on while it lasts, and with a lower
cap the step takes the frame's length. The log says `frame rate: the scene has a fixed step`.

## Speed

Two waits held the board at 60 to 78 fps on the development machine, with neither the CPU nor the GPU busy for much
more than half of the time; without them the first board runs at 170 to 240, at the original resolution as well as at 4K
and in 21:9: the CPU sets the pace.

- **The replay thread** (`nvn_worker.cpp`) is on for this game. `NX_REPLAY_THREAD=0` turns it off.
- **The split of a submit** comes after its last command that may store, not after its last dispatch: the draws without a
  rasterizer (above) come later, and their results made every frame wait for the whole of its GPU work
  (`count_stores`, `nvn_frames.cpp`). The log's `write-backs ... after the whole submit` should stay at 0.

With the replay on its own thread, the game's waits for a submit (`wait_submits`, `nvn_queue.cpp`) are real ones. They
used to end after 2 s, which a first start's pipelines can exceed; now they last until the replay is there.

## Sound

The game uses the SDK's `AudioRenderer`, rendered in process (`hle_audio.cpp`), as Wonder does. Its execution mode is at
another offset than in Wonder's SDK, so it is read from the SDK's own getter. A run is silent if the log says
`audio: ... last result 40299`; headless runs have no sound device, but `audio: mix out: peak ...` shows the level.

## Not done

- Tessellation: 5 shaders (4 evaluation, 1 control) have no stage in the runtime.
- One shader takes a handle from anywhere (the whole texture pool as an array); it gets a dummy texture.
- Two shaders take a handle that is not in a uniform block, and two have an indirect branch whose targets the translator
  did not find, so they may compute something else. The five are listed in `tests/shader_cache_test.cpp`.
- NVN calls seen and not implemented: `SetConservativeRasterEnable` (only ever called with 0 so far).
- `ClearTexture` of a part of a texture, of some channels or of a depth texture is logged and skipped; the game has only
  cleared whole colour targets.

## Submits larger than the upload ring

The first frame of Paratroopa flight (`pp01`) uploads a 128 MB texture in the middle of a submit. The upload ring has
256 MB, and what did not fit wrapped over the submit's own first data, recorded but not run yet, the arguments of
indirect draws among them: the GPU hung and the driver reset it, desktop included. Now what does not fit goes to extra
buffers (`spill_alloc`, nvn_frames.cpp), logged as `the upload ring is full`.

To look at a scene that hangs the GPU, run it on lavapipe: `VK_DRIVER_FILES=<lvp_icd json> NX_GPU_TIMEOUT=25`, with
`NX_ASYNC_PIPELINES=0` so that no draw is left out while its pipeline compiles.

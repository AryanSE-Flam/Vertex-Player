# Vertex Player for Android: work log

Newest entries at the bottom. Old entries are never edited; corrections are new entries.

---

## 2026-11-24, entry 1: step 1 written and built, not yet run on any device

### Status in one line

Step 1 code is written, builds, and its platform-independent part passes a host test.
It has **not run on a phone or emulator yet**, so I do not know whether video appears on
screen. The emulator will not start because the disk is full, and the only other device is
offline. Details are under "Blocked".

### What I did

- Read `Flicks/docs/vertex-architecture/Player-port.md` in full, the boilerplate's Android
  pattern (`droid/app`, `core/init.c`, `core/renderer.c`), and the web player's
  `parseVrtHeader`, `buildAuIndex`, `feedAccessUnits`, `checkSceneBoundary`,
  `parseSpsWH` and `patchSpsConstraintFlags`.
- Inspected `test.vrt` directly with a Python script and with ffmpeg (decoded scene 0,
  frame 40, to a PNG and looked at it).
- Added the library module `vertex-player` (package `com.flam.vertex`) next to the
  existing template module `app`, which the user chose to keep as the demo app.
- Wrote the C code: `json.c` (graph reader), `vrt.c` (header reader), `h264.c` (frame
  cutting and picture size), `renderer.c` (sokol drawing), `player.c` (MediaCodec through
  the NDK, with frame pacing), `jni_bridge.c`, and `sokol_impl.c`.
- Wrote the Kotlin layer: `VertexPlayerView` (a `FrameLayout` holding a `GLSurfaceView`)
  with `playAsset(name, hasAlpha)` and `playFile(file, hasAlpha)`, plus an internal
  `NativeBridge`.
- Demo app: put a `VertexPlayerView` in place of the template's "Hello World" text, called
  `playAsset("test.vrt", hasAlpha = true)`, forwarded `onResume` and `onPause`, and
  copied `test.vrt` and `test.m4a` into its assets. (`test.m4a` is not used until step 4.)
- Copied `sokol_gfx.h` and `sokol_log.h` unmodified from multiplatform-boilerplate
  commit a79cc80 into `vertex-player/src/main/cpp/third_party/sokol`.

### Decisions and why

User decisions, asked directly:
- Keep the template module `app` as the demo app, and do not create a separate `demo` module.
- Minimum Android API 26.
- NDK 27.2.12479018.
- Expose an alpha setting on the view, and have the demo turn it on for `test.vrt`.

My decisions:
- **Drawing the external texture with sokol.** I checked the boilerplate's
  `sokol_gfx.h` for each of these points; the line numbers are in that file.
  - `sg_image_desc.gl_textures` injects an existing texture name, and
    `gl_texture_target` overrides the target (`_sg_gl_create_image`, about line 10233).
    At draw time, `_sg_gl_apply_bindings` binds `img->gl.target` with that name.
  - On OpenGL ES 3, sokol never creates texture views (`gl_texture_views = version >= 430`),
    so it binds the injected name directly.
  - sokol's own samplers always use a mipmap minification filter, because
    `_sg_gl_min_filter` has no "none" case. External textures only allow plain `GL_LINEAR`
    or `GL_NEAREST`, so I create my own OpenGL sampler and inject it with
    `sg_sampler_desc.gl_sampler`.
  - sokol does not delete injected textures or samplers on shutdown (the `injected` checks
    in the discard functions), so the renderer deletes them itself.
  - The header says to call `sg_reset_state_cache()` after any raw OpenGL call. It is called
    after `SurfaceTexture.updateTexImage()` on every draw.
  - The shader is hand-written ES 3.00 using `GL_OES_EGL_image_external_essl3` and
    `samplerExternalOES`. sokol connects texture uniforms by name with `glUniform1i`
    (about line 10547).
  - vertex-core-c3 reviewed this plan against the same header and agreed.
- **Decoding runs in C** with `AMediaCodec`. It outputs to an `ANativeWindow` made from
  a Kotlin `Surface(SurfaceTexture)`, whose texture name C created. `updateTexImage` stays
  in Kotlin, because the C version (`ASurfaceTexture`) needs API 28 and the minimum is 26.
- **All native work happens on the render thread.** On each draw, the native code:
  - feeds free input buffers;
  - takes at most one decoded frame;
  - releases that frame to the surface when it is due (frame k is due at
    t0 + k × 33333 microseconds, where t0 is when frame 0 is released);
  - then draws.

  Nothing waits; every MediaCodec call uses a zero timeout.
- **At most one frame in flight.** A new frame is not released until the SurfaceTexture
  has taken the previous one, which is counted through `onFrameAvailable`. If a released
  frame never arrives within 200 milliseconds, a warning is logged and playback carries on.
  Kotlin also warns if more than one frame is waiting.
- **Frame cutting matches the web player's `buildAuIndex`.** A frame runs from its first
  unit up to and including the first slice. This assumes one slice per picture, which is
  true for `test.vrt` (checked).
- **Scene bound.** The frames come from the scene's table entry up to the next table entry.
  Playback shows frames up to and including the first frame whose time is at least
  `scene.end − one frame`, which is the web player's `checkSceneBoundary` rule. The scene
  clock starts at `Math.floor(scene.start × 1,000,000)` microseconds, as in the web player.
  For scene 0 this means 88 frames (0 to 87), and the last 5 encoded frames (88 to 92) are
  never shown. vertex-core-c3 confirmed this reading against `playbackLoop`, which draws
  first and checks the boundary afterwards. After the last frame, end of stream is queued
  and the last frame stays on screen. Looping is step 2.
- **The decoder gets the sequence and picture headers as `csd-0` and `csd-1`**, plus the
  picture size read from the sequence header.
- **`patchSpsConstraintFlags` is not ported.** The web player zeroes the constraint byte
  (0xC0 becomes 0x00). The likely reason, inferred by vertex-core-c3, is to match a
  WebCodecs codec string. There is no comment in the code saying so. If MediaCodec rejects
  the stream on a device, this is the first thing to try.
- **Alpha.** `hasAlpha` is the view setting OR the header's alpha bit, as in the web player.
  When on, colour comes from the top half and alpha from the red channel of the bottom half.
  - The split is done in picture coordinates first, and the SurfaceTexture matrix is applied
    afterwards. The other order would let the matrix's vertical flip swap the halves.
  - Each half is clamped half a texel inside its own edges, so filtering does not blend the
    two halves.
  - Output is premultiplied, colour times alpha, drawn over opaque black.
  - **This differs from the web player on purpose.** The web player writes straight colour
    into a premultiplied canvas, which vertex-core-c3 and I consider a web bug.
- **The OpenGL context is preserved on pause** (`preserveEGLContextOnPause = true`).
  - If the context is lost anyway, `onSurfaceCreated` runs again. The native side then
    rebuilds sokol and restarts the scene on the new surface. This path is written but
    untested.
- **Teardown.** On detach, the view releases the native player on the render thread and
  waits up to 1 second, logging an error on timeout.

### Corrections to earlier assumptions

- **The brief said `test.vrt` has no transparency. That is wrong.** The header has no alpha
  bit, but H.264 files never carry it there. The coded picture is 512 × 2048: the top
  512 × 1024 is colour, and the bottom 512 × 1024 is an almost entirely white matte.
  vertex-core-c3 measured the matte: mean about 255, minimum 222. vertex-core-c3 agreed
  and corrected its own note.
- **Scene times and byte ranges do not line up exactly:**
  - scene 0 has 93 frames in its bytes, but only 88 are shown;
  - scene 1 has 44 frames in its bytes, and 44 are shown;
  - scene 2 has 924 frames in its bytes, but the time rule would need 925.

  So scene 2's time-based end can never be reached from its own frames, and the web player
  must leave it through its end-of-data fallback. The Android player caps the count at the
  frames that exist. This matters for step 2.

### What I tested and the exact results

- **The untouched template did not build** before I changed anything:
  `Dependency 'androidx.core:core-ktx:1.19.1' requires ... compileSdk of 37`, while the
  template used 36.1. I raised `compileSdk` to 37 in `app` and used 37 in the library.
  Android API 37 is installed. This does not change the minimum or target versions.
- **Host test** (`vertex-player/host-test/run.sh`). It runs the same `vrt.c`, `json.c` and
  `h264.c` on macOS with the address and undefined-behaviour sanitizers. Result:
  `ALL PASSED: 0 failure(s)`. It checks:
  - version 6, H.264, no alpha bit;
  - bundle offset 13895285, stream start 1697;
  - 3 scenes, 3 table entries, 30 frames per second;
  - frames per scene of 93, 44 and 924;
  - each scene starts with its only keyframe exactly at its table offset;
  - scene 0 shows 88 frames;
  - the sequence header is Constrained Baseline, constraints 0xC0, level 4.0, 512 × 2048;
  - the JSON reader handles escapes and rejects a trailing comma.

  The expected numbers come from a separate Python reading of the file.
- **`./gradlew :app:assembleDebug`:** `BUILD SUCCESSFUL`, with no compiler warnings
  (`-Wall -Wextra`). The APK contains `libvertexplayer.so` for arm64-v8a, armeabi-v7a, x86
  and x86_64, plus both assets. CMake used NDK 27.2.12479018.
- **On a device: nothing yet.** See "Blocked".

### Blocked

- **The emulator does not start.** `Pixel_10` exits with
  `FATAL | Your device does not have enough disk space to run avd: Pixel_10`. `df` shows
  1.1 GB free on the data volume. My build outputs total about 100 MB, which is not enough
  to free. I have not deleted anything.
- **The only other device is offline.** It shows up as `192.168.4.37:5555`
  (model `SW_22AE_NF`) and is still offline after `adb reconnect offline`.
- **Emulator graphics note.** The emulator log says `API level 37 requires GLES 3.1,
  forcing software rendering for GLES` (swangle). Even once it boots, its OpenGL is
  software, and I have not confirmed that it exposes `GL_OES_EGL_image_external_essl3`.

### Still unknown or not done

- Everything that happens on a device:
  - whether the extension is present;
  - whether sokol accepts the injected external image and sampler without validation errors;
  - whether the shader compiles;
  - whether MediaCodec accepts the 512 × 2048 stream without the constraint patch;
  - what output format the decoder reports (crop and stride);
  - whether the colour and matte halves come out the right way round, with no seam line;
  - whether pacing holds 30 frames per second.
- The decoder's name is not logged, because `AMediaCodec_getName` needs API 28.
- **Open decision for the user: one player per process.** sokol keeps one global state, so
  only one `VertexPlayerView` can exist at a time. An ad SDK will likely need several, for
  example two ads visible in a scrolling feed. Possible ways out: one shared GL context and
  sokol state that draws all views, or raw OpenGL ES for the video quad without sokol.
- **Open decision for the user: where `hasAlpha` comes from.** For H.264 files, nothing in
  the file says whether the video is stacked colour over alpha.
- Background and foreground: the context is preserved, but the playback clock keeps running
  while paused, so frames come out late after a resume. This is acceptable for step 1 and
  will be revisited with sound in step 4.

---

## 2026-11-24, entry 2: corrections to entry 1, and a one-grep device summary

### Corrections to entry 1 (raised by vertex-core-c3, checked where noted)

- **Entry 1 claimed too early that vertex-core-c3 had corrected its own note.** When I wrote
  "vertex-core-c3 agreed and corrected its own note", it had only agreed in a message. It
  has since fixed the brief file in its scratchpad. `Player-port.md` never said the file had
  no transparency; only the brief I was given did.
- **Entry 1's "H.264 files never carry it there" was too strong.** Bit 1 of the header flags
  means split-frame alpha for any codec, and `parseVrtHeader` reads it the same way for
  H.264. I checked the packager myself, in
  `vertex-bakery/baker/oven/src/main.rs` around lines 278 to 284. It ORs in 0x02 whenever
  `--has-alpha` is passed. Its comment says the H.264 branch of `bake.sh` "never passes
  --has-alpha (legacy ad-meta-driven path preserved)".
  - The accurate statement: today's H.264 bakes leave the bit at 0, and alpha comes from
    the serving `A` field instead. HEVC, VP9 and AV1 bakes can set the bit.
  - This narrows the open decision: the Android app needs the equivalent of the `A` field
    from whatever serves it the file.
  - The player code already does "setting OR header bit", so no code change is needed.
- **Scene 2 detail, confirmed independently by vertex-core-c3.** The scene runs 30.832
  seconds, which is 924.96 frames. The boundary would trip at frame index 924, but the
  last frame that exists is 923, at about 35.3007 seconds against a threshold of about
  35.3327. So the web player leaves scene 2 only through `tryAdvanceAtEof`.
  - **To do in step 2:** when a scene's frames run out, follow its complete edge. Here that
    goes from scene `aab` to scene `aaa`, the loop scene. Do not rely on the time rule alone.

### What I did

- Added a one-grep summary so the first device run answers all open questions at once.
  Find it with `adb logcat -s VertexPlayer | grep "STEP1 SUMMARY"`. There are two lines:
  - `first-frame-drawn` is printed when the first decoded frame is drawn.
  - `3s-after-load` is printed 3 seconds after the load call, even if setup or decoding
    failed. It only needs the GLSurfaceView to be drawing.
- Each line reports:
  - the result of the `GL_OES_EGL_image_external_essl3` check;
  - whether sokol setup succeeded, and the state of the image, view, sampler, shader and
    pipeline (2 is valid, 3 is failed; a failed shader means it did not compile or link);
  - how many sokol error and warning lines were logged, which includes validation errors.
    This uses a logger wrapper that counts lines and then forwards them to sokol's own
    logcat logger;
  - the GPU name;
  - whether the load succeeded;
  - whether the decoder failed, and its output format: width, height, stride, slice height
    and crop;
  - frames expected, fed, released, latched, latch timeouts, late frames, and maximum
    lateness.
- The existing `player: scene 0 done: ...` line still reports the end of the scene. That
  matters because scene 0 lasts about 2.93 seconds plus startup, so the 3-second line may
  arrive before the scene ends.

### What I tested and the exact results

- `./gradlew :app:assembleDebug`: `BUILD SUCCESSFUL`, with no compiler warnings.
- Host test: `ALL PASSED: 0 failure(s)`.
- On a device: nothing yet. The blocker from entry 1 is unchanged: 1.1 GB free disk,
  the emulator refuses to start, and `192.168.4.37:5555` is offline. I have deleted nothing.

### Still unknown

- Everything listed under "Still unknown or not done" in entry 1. The summary lines exist
  to answer those in one run.
- "Dropped" frames are reported as latch timeouts. If Kotlin sees more than one frame
  waiting, it logs a warning, but that count is not in the native summary. Those frames are
  delayed by a draw, not lost, because Kotlin consumes one per draw.

---

## 2026-11-24, entry 3: first device runs, on the emulator. The picture is correct; 30 frames per second is not met

### Status in one line

On the `Pixel_10` emulator, scene 0 decodes and draws correctly: the right half of the
frame, the right way up, the right shape, every frame in order, ending on frame 87.
**Pacing fails there:** 88 frames took 6.9 seconds in run 1 and about 26 seconds in run 2,
instead of 2.9. The measurements point at the emulator's software graphics, not at the
player's pacing logic, but 30 frames per second has **not** been shown on any device.

### Device

- Emulator `Pixel_10`, Android API 37, arm64. It started once the user freed disk space
  (3.5 GB free).
- The emulator log says: `API level 37 requires GLES 3.1, forcing software rendering for
  GLES` (swangle).
- GL_RENDERER is `Android Emulator OpenGL ES Translator (ANGLE (Google, Vulkan 1.3.0
  (SwiftShader Device ...)))`.
- The decoder is `c2.goldfish.h264.decoder`, the emulator's decoder.
- **No real phone has been tested.**

### What worked, as logged by STEP1 SUMMARY (run 1, and the same in run 2)

- `essl3_external=yes`. The external texture extension is present, on the emulator only.
- `sokol_setup=ok`.
- `states(image,view,sampler,shader,pipeline)=2,2,2,2,2`: all valid, so the shader
  compiled and linked.
- `sokol_errors=0 sokol_warnings=0`, so sokol accepted the injected external image and
  sampler with no validation complaints.
- `load=ok`, `decoder failed=no`.
- **MediaCodec accepted the stream without the web player's constraint-byte patch.**
- The decoder's output format is 512 × 2048 with `crop: Rect(0, 0, 511, 2047)`. It
  reported no stride or slice height (-1), and colour format 2130708361 (a Surface output
  format). So there is no padding for this file.
- Run 1 end line: `fed 88, released 88, latched 88, dropped 0, late 86 (max 4015169 us),
  first-to-last release 6915.1 ms (ideal 2900.0 ms)`.
- No latch timeouts in either run.

### Picture checks, from screenshots compared with ffmpeg decodes of the same frames

- The picture occupies screen rows 172 to 2331, which is 1080 × 2160. That is exactly
  1:2, correct for the 512 × 1024 colour half, with black bars above and below.
- Only the colour half is drawn, the right way up. None of the white matte is visible.
- The held last frame matches frame 87 best:
  - frame 87: 35.0 dB PSNR;
  - frame 92: 29.5 dB;
  - frame 0: 28.1 dB.

  This agrees with the log line "released 88", so frames 88 to 92 are never shown.
- **No seam at the colour and matte boundary.** The bottom 32 picture rows match the
  reference at 46.8 dB PSNR. The last row is screen (94, 80, 72) against reference
  (93, 80, 71); a matte bleed would push it toward white. The first row also matches
  within 2 levels.
- The vertical streaks at the bottom of the picture are in the video itself: they are the
  floor reflection.

### Pacing: measured, not guessed

- I added a pacing line at the end of the scene: draw ticks while playing, and the time
  from releasing a frame to SurfaceTexture picking it up.
- Run 2 result: `90 draw ticks while playing (average 286.9 ms per tick), release-to-latch
  average 263.2 ms, max 611.5 ms`.
- So the GLSurfaceView draw loop itself ran at about 3.5 ticks per second. The player
  released exactly one frame per tick, and each frame was picked up within about one tick.
- The one-frame-in-flight rule therefore costs about one tick per frame. At a normal
  60 ticks per second that still allows up to 60 frames per second. On this emulator the
  limit is the draw tick rate, which is software rendering of a 1080 × 2424 surface.
- Run 1 was faster (6.9 seconds for 88 frames, so about 78 milliseconds per frame) than
  run 2 (about 290 milliseconds). The emulator had just booted and was probably still busy;
  this is a guess.
- **This is still a failure of the step 1 goal until it is shown on a real phone.**

### Other findings

- **The 3-second summary line can mislead.** In run 2 the load happened at 18:07:59.681
  but the decoder only started at 18:08:03.758, so `3s-after-load` showed 0 frames although
  playback was fine. I have not found where those 4 seconds went. A guess is slow GL surface
  creation on the loaded emulator. The `first-frame-drawn` line and the end-of-scene lines
  are the reliable ones.
- The goldfish decoder service logged `decoder function returned error but continuing for
  this codec` twice in run 2, and the codec configuration logged `config failed =>
  CORRUPTED` and `setOutputSurface -- failed to set consumer usage (6/BAD_INDEX)`. Decoding
  still produced all 88 frames correctly. I am treating these as emulator decoder noise, but
  I have not proven that.
- **Behaviour when late:** the player shows every frame, late, in slow motion. It does not
  skip frames to catch up. The web player keeps picture timing tied to sound (step 4), so
  whether to skip late frames is a decision for step 4. It is written down here so it does
  not get lost.

### Still unknown

- 30 frames per second on a real phone, and whether the essl3 external extension exists on
  real phone GPUs.
- Background and foreground, and context loss: not exercised yet.
- Everything else in entry 1's "Still unknown" list that is not answered above.

---

## 2026-11-24, entry 4: step 1 plays on a real phone. The picture is correct; timing is about 5 to 10% slow, with the cause measured

### Status in one line

On a Samsung Galaxy A15 5G, scene 0 plays correctly through sokol and MediaCodec: every frame
in order, none lost, the right picture, ending on frame 87. **The 88 frames take 3.05 to
3.24 seconds instead of 2.90**, which is about 27 to 29 frames per second. The measurements
show why: the decoder sometimes hands frames over late, and the clock rule copied from the
web player turns each late frame into a permanent shift.

### Device

- Samsung SM-A156E (Galaxy A15 5G), serial RZCX90FM6BP, connected by USB by the user.
- Android 16 (API 36), MediaTek MT6835.
- GPU: `GL_RENDERER=Mali-G57 MC2`, `OpenGL ES 3.2 v1.r38p1`.
- Display 1080 × 2340, running at 90 Hz (`renderFrameRate 90.0`).

### Changes since entry 3

- **Pacing now mirrors the web player's no-sound clock** (`playbackLoop`, VertexPlayer.ts
  around lines 3409 to 3437; I read them myself after vertex-core-c3 pointed to them).
  vertex-core-c3 confirmed, and I read, that the web player never skips a decoded frame.
  - When the next frame is more than 200 ms late, the clock is re-anchored so that frame is
    due now. The late frame is still shown.
  - Two frames are never released less than half a frame apart. When that would happen, the
    clock is re-anchored to one frame after the previous release.
- **Startup timeline in the summary**, at vertex-core-c3's request. It gives milliseconds
  after the play call for:
  - the file read starting and ending, and the header being parsed;
  - GL setup starting and ending, and the surface being handed to the decoder;
  - the decoder being configured and started;
  - the first input, first output, first release and first latch.

  Kotlin passes `System.nanoTime()`. **Assumption, not verified:** that this uses the
  same clock as C's CLOCK_MONOTONIC. The numbers come out consistent, which supports it.
- The 3-second line now says `decoder=NOT STARTED YET` when the decoder has not started.
- Each late frame is now logged with its cause: the decoder handed it over after its due
  time, a latch wait held it back, or neither (draw-tick timing). The end-of-scene line
  gives counts by cause.

### Results on the phone

Four runs, all `essl3_external=yes`, sokol states `2,2,2,2,2`, `sokol_errors=0
sokol_warnings=0`, `fed 88, released 88, latched 88, dropped 0`, `latch_timeouts=0`.
Runs p1 and p2 used the build without the per-cause late logging; p3 and p4 used the build
with it.

| run | first frame after play call | 88 frames took (ideal 2900 ms) | draw tick | late frames | clock re-anchors (late / half-frame) |
|---|---|---|---|---|---|
| p1 cold | 1361.9 ms | 3239.7 ms | 14.3 ms | 8, max 56.1 ms | 0 / 8 |
| p2 warm | 1248.3 ms | 3202.9 ms | 12.7 ms | 5, max 87.3 ms | 0 / 8 |
| p3 warm | (not captured) | 3047.4 ms | 11.5 ms | 1, max 39.0 ms | 0 / 5 |
| p4 warm | (not captured) | 3060.1 ms | 13.8 ms | 8, max 53.6 ms | 0 / 5 |

Late frames by cause, in p3 and p4 together:
- decoder handed it over late: 7 (by 44 to 54 ms each);
- waited for the previous frame to latch: 0;
- draw-tick timing: 2.

**The one-frame-in-flight rule caused none of the lateness.** Release-to-latch averaged
12.8 to 16.1 ms, about one 90 Hz tick.

### Startup timeline, p1 cold (milliseconds after the play call)

- read 3.5 to 267.6;
- header parsed 325.1;
- GL setup 337.2 to 527.1;
- surface handed over 531.1;
- decoder configured 758.2, started 942.5;
- first input 976.1;
- first output 1349.6;
- first latch 1361.9.

p2 warm was similar: first latch at 1248.3, with the decoder taking 505 ms from first input
to first output.

**The largest single cost is the decoder's first output, 375 to 505 ms after its first
input.** Configuring and starting the decoder takes another 280 to 410 ms. There is no
unexplained 4-second gap on the phone. The 4 seconds seen on the emulator in entry 3 are
still unexplained, and the emulator was not rerun with the timeline.

### Picture on the phone (screenshot compared with ffmpeg decodes)

- The picture box is 1062 × 2125, x from 9 to 1070, ratio 0.4998 (expected 0.5). The
  phone's view is shorter than 1:2, so the bars are at the sides. This is correct
  aspect-fit behaviour.
- PSNR against frame 87 is 33.6 dB, against frame 92 29.3 dB, and against frame 0
  28.0 dB, so the held frame is frame 87.
- The bottom 32 rows match frame 87 at 43.6 dB. The last row is (91, 81, 74) on screen
  against (93, 80, 71) in the reference, so there is no seam and no matte bleed. The first
  row is (149, 84, 16) against (142, 82, 18).
- Only the colour half is shown, the right way up.
- My first measurement script wrongly treated the near-black status and navigation bars as
  picture and printed meaningless numbers (12 dB). I replaced it with detection based on
  the pure-black side bars. The numbers above come from the corrected script.

### Why it is slower than 30 frames per second: measured, with one inference

- Measured: 7 of 9 late frames came from the decoder handing them over 44 to 54 ms after
  they were due.
- Measured: the half-frame rule re-anchored the clock 5 to 8 times per run. Each re-anchor
  makes the lateness permanent instead of catching up. The 147 to 340 ms lost per run is
  the same order as those late frames added together.
- **Inference, not verified:** the decoder cannot build a lead because it decodes into the
  SurfaceTexture's small buffer queue. The latched frame, the held frame and any in-flight
  frame all occupy buffers. The web player, by contrast, keeps up to 24 decoded frames
  queued. I have not counted the buffers.

### Decisions this raises (for the user; not acted on)

1. **Keep exact web parity**, which never catches up after a late frame and so drifts
   slower, or **allow catch-up** for small lateness, which keeps 30 frames per second on
   average but differs from the web player. With sound (step 4), sound drives the clock and
   this matters less.
2. **Whether to give the decoder more lead.** For example, the decoder could write into its
   own queue of textures, so the player can hold several decoded frames, as the web player
   does. This is more work and needs a design.

### Still unknown

- The SurfaceTexture buffer count, and whether a deeper decoder lead removes the late frames.
- Background and foreground on the phone, and context loss: not exercised yet.
- The emulator's 4-second start delay. The emulator is still running; I did not rerun it.

---

## 2026-11-24, entry 5: decoded-frame queue (web parity). Step 1 now runs at about 30 frames per second on the phone

### Status in one line

With a queue of decoded frames, scene 0 plays on the Galaxy A15 5G with **0 late frames in
4 of 4 runs**. The 88 frames take 2924.9 to 2975.6 ms against an ideal 2900.0 ms, which is
29.6 to 30.0 frames per second. The picture is unchanged and correct. **I consider step 1
working on a real phone.**

### What I did

- vertex-core-c3 pointed out that the web player keeps decoded frames queued ahead (its
  `frameQueue` holds up to 24), while `player.c` held only one dequeued output. That makes a
  queue parity, not a new product decision.
- `player.c` now keeps dequeuing outputs into a queue of up to 32 frames, each with its
  buffer index, presentation time and the time it was handed over. Each draw tick it
  releases only the head, and only when it is due. There is still at most one frame in
  flight to the SurfaceTexture.
- The end-of-scene line now reports the most decoded frames held at once.
- Late-frame lines now include how many decoded frames were held at that moment.
- Input feeding is unchanged. It feeds every free input buffer, but never past the scene's
  frame count. This is not capped at the web player's 8 pending frames; I have not seen a
  reason to cap it.

### Correction to entry 4

**Entry 4's inference was wrong.** I guessed that the decoder had no lead because it decodes
into the SurfaceTexture's few buffers. In fact the codec handed over up to 19 decoded frames
at once on this phone. The limit was my own code, which dequeued only one output at a time.
The measured part of entry 4 still stands: the late frames there really were handed over
late, because nothing ahead of them had been dequeued.

Also, about System.nanoTime: entry 4 already called it an assumption that System.nanoTime
uses the same clock as C's CLOCK_MONOTONIC. To be explicit: neither vertex-core-c3 nor I
has checked the Android source for this. The consistent numbers support it without proving
it.

### What I tested and the exact results

Galaxy A15 5G, four runs (q1 to q4) after reinstalling. All four had `fed 88, released 88,
latched 88, dropped 0`, `late 0`, `late frames by cause: decoder 0, latch wait 0, other 0`,
and `most decoded frames held at once 19`.

| run | 88 frames took (ideal 2900 ms) | max lateness | draw tick | release-to-latch | half-frame re-anchors |
|---|---|---|---|---|---|
| q1 | 2927.6 ms | 24.8 ms | 11.1 ms | 10.8 ms | 1 |
| q2 | 2964.5 ms | 22.5 ms | 11.1 ms | 10.6 ms | 3 |
| q3 | 2924.9 ms | 23.1 ms | 11.1 ms | 11.1 ms | 1 |
| q4 | 2975.6 ms | 27.9 ms | 11.1 ms | 11.1 ms | 3 |

- The remaining 25 to 76 ms of drift comes from 1 to 3 half-frame re-anchors per run, which
  is web parity. A 33.3 ms frame does not divide evenly into 11.1 ms ticks, so releases
  wobble by up to one tick. vertex-core-c3 agreed to keep this as parity.
- Picture after q4: the box is 1062 × 2125 at rows 80 to 2204. It matches frame 87 at
  33.6 dB against 29.3 dB for frame 92, identical to entry 4.
- Startup was much faster in these runs: the first frame was latched at 317 to 393 ms after
  the play call, against 1248 to 1362 ms in entry 4. **That is not caused by this change.**
  Every stage got faster, including the file read (77 to 114 ms, against 124 to 264 ms),
  GL setup and decoder configuration. All of those happen before the first output, when the
  queue is not involved yet. First input to first output also fell, from 374 to 505 ms down
  to 70 to 72 ms. The cause is unknown. Guesses, all unverified: the phone's power or
  thermal state, or caches that were cold right after the first install.

### Still unknown or not done

- Why startup time varies so much between runs on the same phone.
- Background and foreground, and context loss: not exercised.
- Only one phone model has been tried.
- Open decisions from earlier entries, still for the user:
  - one player per process, because sokol keeps one global state;
  - where the alpha setting comes from (the equivalent of the serving `A` field).
- The catch-up versus parity question from entry 4 now has numbers: about 1 to 2.6% drift
  per scene with no sound. It is still the user's call; I have not changed anything for it.

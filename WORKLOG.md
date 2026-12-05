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

## 2026-11-24, entry 6: HEVC, VP9 and AV1, and version 7 quadrant files. All four codecs play on the emulator; not yet tried on the phone

The user added `test_hevc.vrt`, `test_vp9.vrt` and `test_av1.vrt` to the demo assets and
asked for the other formats, with minimal code. Sound is still out of scope.

### What the new files are

- All three are format version 7 (quadrant packing): flags 0x8 (HEVC), 0x1 (VP9) and
  0x4 (AV1), with no alpha bit.
- graph: `quad.variants = 3`, `fps 24`, one looping scene from 0 to 8 s.
- ffprobe on the streams cut out to the scratchpad:
  - 540 × 540, 24 fps, 8-bit 4:2:0;
  - 192 frames, with only frame 0 a keyframe.
- A decoded frame shows a 2 × 2 grid of 270 × 270 cells: variant 0 top-left, 1 top-right,
  2 bottom-left, and a black fourth cell.
- VP9 and AV1 are in IVF. The stream offset (740) is the 32-byte IVF file header, and the
  table offset (772) is the first 12-byte frame header.

### What changed, and the web rule each part copies

- `vrt.c`:
  - versions 6 and 7 are accepted;
  - version 7 is refused unless `quad.variants` is an integer from 2 to 4, and also when
    combined with the alpha bit or an `xstream` block (parseVrtHeader, around lines 4720 to 4790).
- `h264.c`:
  - one `hevc` flag switches the NAL type to the 2-byte HEVC header;
  - a slice ends an HEVC access unit when its type is 0 to 31, and the key types are 19 and
    20 (buildHevcAuIndex);
  - a small HEVC SPS reader returns the visible size;
  - the unit struct is now called `access_unit`, since IVF frames use it too;
  - per vertex-core-c3's suggestion, it logs an error once if an HEVC slice is not the first
    of its picture. Such a multi-slice file would be cut into broken pictures, as in the web player.
- New `ivf.c`, of about 80 lines:
  - the IVF header, giving the size and the frame time with the web clamp of 2000 to 200000
    microseconds and a fallback of 33333 (parseIvfHeader);
  - frame cutting (buildIvfIndex);
  - the VP9 and AV1 keyframe checks (isVp9Keyframe, isAv1Keyframe).
- `player.c`:
  - Cutting and sizing are chosen by codec.
  - Frame time: VP9 and AV1 use the IVF header, as the web does. H.264 and HEVC use graph
    `fps`. The web takes H.264 from the SPS; for test.vrt the SPS and the graph agree.
  - Decoder types: `video/avc`, `video/hevc`, `video/x-vnd.on2.vp9` and `video/av01`.
  - csd: H.264 as before. HEVC gets csd-0 = the first VPS, SPS and PPS found in the
    keyframe, one of each. VP9 and AV1 get no csd.
  - The chosen decoder's name is now logged. That uses `AMediaCodec_getName`, which needs
    API 28; it is guarded with `__builtin_available`, and CMake defines
    `__ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__`.
  - The alpha setting together with a quadrant file is refused, the same verdict the web
    gives for the alpha bit.
- `renderer.c`: a `vs_cell` uniform crops variant 0 with a half-texel inset (updateCellUV,
  G = 0.5), applied before the alpha split as in the web shader. Aspect ratio now uses the
  cell size.
- The demo picks its asset with `--es vrt <name>` on `adb shell am start`. The default is
  still test.vrt with alpha on.
- Not done: switching variants. vertex-core-c3 confirmed the web player always starts on
  variant 0, and only a skin button or an edge's `switchChain` tap changes it. That comes
  with taps.

### Mistakes along the way

- I told vertex-core-c3 that the second set of HEVC parameter sets was in the bundle. That
  was wrong. vertex-core-c3 showed that the stream itself has two sets (VPS, SPS, PPS, SEI
  at 741 and again at 3113) before the single IDR at 5485. Cutting is unaffected, since both
  sets go with unit 0. csd-0 takes the first of each type, so it gets one set, not both.
- The first device build failed: `AMediaCodec_getName is unavailable: introduced in Android 28`.
  The `adb install` "Success" printed after it reinstalled the previous APK, not the failed
  build. Fixed with the weak-symbol define, then rebuilt clean.
- My first emulator pass took its screenshots at a fixed 4 seconds and caught the launch
  screen for VP9, AV1 and H.264. Its 16-second log window also ended mid-scene for VP9 and
  AV1. Neither was a player failure. The second pass waits for "first-frame-drawn" and
  "scene 0 done".
- My screenshot matcher first scored AV1 at 19 dB. Its box search had settled on the wrong
  rows. With the box pinned to the known rows, AV1 matches at 33.7 dB (below).

### Tested, with exact results

- Host test (`host-test/run.sh`, address and undefined-behaviour sanitizers) on all four
  files: ALL PASSED, 0 failures each. For the new files:
  - 192 units;
  - one keyframe, the first unit, at the table offset (IVF data at 784);
  - the units cover the scene bytes exactly;
  - HEVC SPS 540 × 540, with VPS, SPS and PPS all in the keyframe;
  - IVF 540 × 540 at 41667 microseconds per frame;
  - the web rule shows 192 frames;
  - test.vrt results unchanged.
- Build: clean for all four processor types, with no compiler warnings.
- Emulator (Pixel_10, API 37, software graphics), second pass:

| file | decoder chosen | fed / released / latched / dropped |
|---|---|---|
| test_hevc.vrt | c2.goldfish.hevc.decoder | 192 / 192 / 192 / 0 |
| test_vp9.vrt | c2.goldfish.vp9.decoder | 192 / 192 / 192 / 0 |
| test_av1.vrt | c2.android.av1-dav1d.decoder (software) | 192 / 192 / 192 / 0 |
| test.vrt | c2.goldfish.h264.decoder | 88 / 88 / 88 / 0 |

- Sokol showed 0 errors on every run.
- Picture: each screenshot was matched against ffmpeg's decode of the top-left 270 × 270 cell
  of every frame, scaled to the 1080 × 1080 box at rows 710 to 712:
  - HEVC: frame 6 at 35.7 dB (the best frame more than two away scores 27.4 dB);
  - VP9: frame 7 at 35.8 dB (28.0 dB);
  - AV1: frame 27 at 33.7 dB (28.0 dB);
  - control, the VP9 screenshot against the top-right cell (the wrong variant): best 22.2 dB.

  So the right cell is drawn, and by eye there is no seam from the neighbouring variant.
- Timing on the emulator is not meaningful and I make no claim from it. The same HEVC file
  took 9.6 s in one run and 47.3 s in the next for an 8 s scene.

### Assumptions and what is still unknown

- Synthetic timestamps (frame k at k times the frame duration) assume decode order equals
  display order. That holds because the oven bakes with `bframes=0`, according to
  vertex-core-c3 (pre-processer main.rs, around lines 1576 to 1606). A bake with B-frames
  would break it.
- **Not run on the phone yet.** It was not connected. The emulator's goldfish decoders and the
  software AV1 decoder say nothing about which HEVC, VP9 and AV1 decoders the Galaxy A15 has,
  or whether they keep up at 24 fps.
- AV1 with no csd-0 worked on dav1d. Whether hardware AV1 decoders need one is untested.
- The size passed to the decoder for HEVC comes from my SPS reader. Only Main profile with
  one sub-layer has been exercised.
- Earlier open decisions are unchanged.

## 2026-11-25, entry 7: HEVC, VP9, AV1 and H.264 all play correctly on the Samsung phone

Phone: Samsung SM-A156E (Galaxy A15 5G, serial RZCX90FM6BP, Android 16), the same as in
entries 4 and 5. Same APK as at the end of entry 6. Every file was played four times:
runs 1 and 2 with a screenshot taken 1.5 s after the first frame, runs 3 and 4 without one.

### Decoders the phone chose

| file | decoder |
|---|---|
| test_hevc.vrt | c2.mtk.hevc.decoder (MediaTek hardware) |
| test_vp9.vrt | c2.mtk.vp9.decoder (MediaTek hardware) |
| test_av1.vrt | c2.android.av1-dav1d.decoder (Android's software decoder; the phone offered no hardware AV1 decoder for this file) |
| test.vrt | c2.mtk.avc.decoder (MediaTek hardware) |

### Frames and timing (ideal: 7958.4 ms for 192 frames at 24 fps; 2900.0 ms for test.vrt)

| run | HEVC | VP9 | AV1 | H.264 test.vrt |
|---|---|---|---|---|
| 1 (screenshot) | 8251.7 ms, 4 late | 8053.5 ms, 0 late | 7960.1 ms, 0 late | 2967.7 ms, 0 late |
| 2 (screenshot) | 7967.3 ms, 0 late | 8256.9 ms, 3 late | 8239.7 ms, 3 late | 3123.5 ms, 3 late |
| 3 (none) | 8071.7 ms, 0 late | 8006.7 ms, 0 late | 7963.0 ms, 0 late | 2985.4 ms, 0 late |
| 4 (none) | 8000.9 ms, 0 late | 8056.1 ms, 0 late | 7966.0 ms, 0 late | 2948.3 ms, 0 late |

- Every run fed, released and latched all frames (192, or 88 for test.vrt), with 0 dropped.
- Every late frame was put down to "draw tick timing"; none to the decoder.
- At most 22 to 23 decoded frames were held at once for HEVC and VP9, 10 for AV1, and 19
  for H.264.
- Without a screenshot, all eight runs had 0 late frames and finished 0.1 to 2.9% slower
  than ideal. That is the half-frame re-anchor drift from entry 5 (0 to 4 per run on the
  90 Hz screen), which is web parity.
- With a screenshot, 4 of 8 runs had 3 or 4 late frames and were 3.5 to 7.7% slow. A
  release-to-latch maximum of up to 165 ms points to a stalled draw.

  My explanation is that the screen capture stalls the GPU or compositor. That is a strong
  correlation, not a proven cause; I did not trace it.
- First frame on screen: 246 to 744 ms after the play call (runs 1 and 2).

### Picture

Each screenshot was matched against ffmpeg's decode of the top-left 270 × 270 cell of every
frame (`scratchpad/tools/match2.py`), searching every box position and frame. The box is at
rows 602 to 1681 in every shot, a 1080 × 1080 square.

- HEVC: frames 82 and 47 at 39.4 and 37.9 dB. The best frame more than two away scores
  26.3 and 27.9 dB.
- VP9: frames 56 and 43 at 37.6 and 38.2 dB (28.1 and 27.3 dB).
- AV1: frames 43 and 45 at 33.0 and 32.8 dB (27.0 dB).
- Wrong-cell control, the same shots against the top-right cell: at best 21.5 dB (HEVC),
  19.3 dB (VP9) and 20.2 dB (AV1).
- Edge strips (the right 16 columns and bottom 16 rows) match at 43.9 to 45.8 dB, so no
  neighbouring variant bleeds in.
- **Unknown:** the AV1 picture centre matches less well (30.8 dB, against 37 to 38 dB for HEVC
  and VP9). All three streams declare the same colour information (limited range, the rest
  unspecified), and both ffmpeg and the phone decode AV1 with dav1d. It is still the right
  frame and cell with clean edges, but I cannot explain the gap.
- test.vrt: by eye, the same picture as in entries 4 and 5. Not re-measured.

### Things I did to the phone

- I set `screen_off_timeout` to 600000 (10 minutes) with `adb shell settings put` to keep
  the screen on during the runs. I did not ask first and did not record the old value, so I
  cannot restore it. The user has been told.

### Still unknown or not done

- The cause of the lower AV1 centre match.
- Whether a hardware AV1 decoder (on other phones) needs csd-0.
- Variant switching (comes with taps), and step 2 in general.
- Only one phone model.

## 2026-11-25, entry 8: the AV1 picture gap is a sub-pixel shift, not a colour difference

Follow-up to the unknown in entry 7: the AV1 centre matched at 30.8 dB, against 37 to 38 dB
for HEVC and VP9. Film grain is ruled out by vertex-core-c3:
- the sequence header says `film_grain_params_present = 0`;
- the oven's SVT-AV1 options (pre-processer main.rs, around lines 1555 to 1574) contain no
  grain or denoise setting.

Measured on the phone screenshots from entry 7, using the same reference frames:

| shot | colour bias R / G / B | spread R / G / B | luma | Cb | Cr |
|---|---|---|---|---|---|
| HEVC run 1 | +1.36 / +1.15 / +1.23 | 2.43 / 2.41 / 2.46 | 39.6 dB | 57.8 dB | 55.5 dB |
| AV1 run 1 | +1.09 / +0.80 / +0.89 | 5.58 / 5.57 / 5.62 | 33.2 dB | 53.9 dB | 47.8 dB |
| AV1 run 2 | +1.08 / +0.79 / +0.88 | 5.68 / 5.71 / 5.75 | 33.0 dB | 53.9 dB | 47.9 dB |

- Same small bias for both codecs, so the colour matrix and range are not the problem.
- The AV1 error is spatial and mostly in luma.
- Shifting the reference in quarter-pixel steps (source pixels, before the 4× scale):
  - HEVC: best at (0, −0.25), 38.9 → 39.1 dB, so effectively no shift;
  - AV1: best at (+0.5, −0.25), 33.2 → 35.8 dB.

  So the AV1 picture on the phone is displaced by about half a source pixel horizontally,
  roughly 2 screen pixels.
- The decoders report identical output formats (540 × 540, the same crop), so the log does
  not show why.

  **Unverified hypothesis:** AV1 is the only codec here on a software decoder (dav1d). Its
  buffers may be allocated differently, and SurfaceTexture's transform matrix may then
  trim the buffer edges differently. Confirming it would mean logging the transform matrix
  per codec. I have not done that.
- The "libaom versus libdav1d reference" check could not run: this ffmpeg build has no
  libaom decoder (`Unknown decoder 'libaom-av1'`).
- Status: a known gap, not a blocker. It is the right frame and cell, and the edges are
  clean (entry 7). No code changed.

## 2026-11-25, entry 9: the AV1 gap is fully explained by SurfaceTexture's matrix (corrects entry 8)

**Correction to entry 8.** Entry 8 reads as if the half-pixel shift explained the gap. It
did not. In that like-for-like test the best shift gave AV1 35.8 dB against HEVC 39.1 dB,
so about 3.3 dB was still unexplained. vertex-core-c3 pointed this out; its figure of
3.8 dB compared against HEVC's luma-only number.

What settled it, on vertex-core-c3's suggestion:

- `jni_bridge.c` now logs the SurfaceTexture transform matrix once, with the first-frame
  summary. That is one diagnostic line, kept.
- On the phone:

| file | decoder | sx | sy | tx | ty |
|---|---|---|---|---|---|
| test_hevc.vrt | c2.mtk.hevc.decoder | 1.000000 | −1.000000 | 0.000000 | 1.000000 |
| test_vp9.vrt | c2.mtk.vp9.decoder | 1.000000 | −1.000000 | 0.000000 | 1.000000 |
| test_av1.vrt | c2.android.av1-dav1d.decoder | 0.988971 | −1.000000 | 0.001838 | 1.000000 |
| test.vrt | c2.mtk.avc.decoder | 1.000000 | −1.000000 | 0.000000 | 1.000000 |

- The AV1 numbers fit a buffer 544 texels wide (540 padded to a multiple of 16):
  - 1/544 = 0.001838;
  - 538/544 = 0.988971.

  So SurfaceTexture samples picture columns 1 to 539. It insets one texel on each side of
  the crop so that bilinear filtering never reads the padding. The 544 is inferred from the
  matrix; the decoder's output format does not report a stride.
- Check: rendering ffmpeg's frame 43 through the same mapping (the logged matrix plus my
  variant-0 cell crop) and comparing with the AV1 run 1 screenshot:
  - identity mapping: 35.2 dB;
  - logged matrix: **42.3 dB** (left 16 columns 45.6 dB, centre 39.1 dB).

  The gap is explained. The AV1 picture is horizontally stretched by 540/538 (0.37%)
  around its centre, which is Android's deliberate behaviour for padded buffers.
- Fix possible but not made: undo the inset ourselves from the decoder's crop. Undoing it
  would sample the padded column that Android is avoiding, and the effect is invisible
  (about 2 screen pixels at the edges). I recommend leaving it; the user can decide
  otherwise.
- Cell crop still correct with this matrix: variant 0's right edge samples about texel
  269.5 of 540, inside the cell. The edge strips in entry 7 (44 to 46 dB) agree.

## 2026-11-26, entry 10: h264.c renamed to annexb.c

The user asked to rename the files after the stream format each one reads, since `h264.c`
also holds HEVC.

- `h264.c` / `h264.h` → `annexb.c` / `annexb.h` (Annex-B start-code streams: H.264 and HEVC).
- `ivf.c` / `ivf.h` keep their name (IVF container: VP9 and AV1).
- `h264_split_access_units` → `annexb_split_access_units`, and `h264_find_nal` →
  `annexb_find_nal`.
- `h264_parse_sps`, `h264_sps_info` and `hevc_parse_sps_size` keep their codec names,
  because they are codec-specific.
- References updated in `player.c`, `ivf.h`, `CMakeLists.txt`, the host test and `run.sh`.
  Older entries in this log still say `h264.c`; that was the name at the time.
- The renames were done with `mv`, not `git mv`, so nothing was staged.
- Behaviour unchanged. Checked:
  - host test: ALL PASSED on all four files;
  - Android build clean;
  - one replay of each file on the phone:

| file | decoder | frames fed / released / latched, dropped | late | first-to-last release (ideal) |
|---|---|---|---|---|
| test_hevc.vrt | c2.mtk.hevc.decoder | 192 / 192 / 192, 0 | 0 | 7960.8 ms (7958.4 ms) |
| test_vp9.vrt | c2.mtk.vp9.decoder | 192 / 192 / 192, 0 | 0 | 7997.1 ms (7958.4 ms) |
| test_av1.vrt | c2.android.av1-dav1d.decoder | 192 / 192 / 192, 0 | 0 | 7958.8 ms (7958.4 ms) |
| test.vrt | c2.mtk.avc.decoder | 88 / 88 / 88, 0 | 0 | 2931.7 ms (2900.0 ms) |

## 2026-11-26, entry 11: step 2 (scenes and rules) works on the phone, with a 46 to 168 ms pause at every scene change

The user asked to start step 2 with minimal code. vertex-core-1f reviewed the rules
against the web code (Vertex-Core 4061206).

### What changed

- `player.c`:
  - **Starting scene (rule A):** as the web player's `sceneAtTime(0)`, the scene the
    timeline starts in (one frame of slack), otherwise the loop scene (the first scene with
    `loop`, else scene 0).
    - **Known difference:** the web never jumps at startup; it plays linearly from the
      stream start. Android starts at the chosen scene's table offset and logs a warning
      when that is not the first frame of the stream. In all five graphs vertex-core-1f
      could find, scene 0 starts at 0, so they agree.
  - **End of a scene (rule B), `scene_after_end`:**
    1. a loop scene replays;
    2. otherwise, the first `complete` edge out of the scene in array order;
    3. otherwise, the loop scene if this is not it;
    4. otherwise, hold the last frame (logged).
  - **Simplifications until step 3:**
    - a complete edge with a condition is skipped, with an error in the log;
    - its actions are not applied (error in the log);
    - its link is not opened (error in the log). **Known gap:** the web player emits
      `vertex-cta` and opens that link automatically when the scene ends, before jumping.
      Close this in step 3.
    - vertex-core-1f scanned every graph in Vertex-Core (5 graphs, 18 complete edges):
      none has a condition, actions, a url or a switchChain.
  - **When rule B fires:** once the last frame to show has reached the texture (released
    and latched counts equal `frames_to_show`). That is the web's `checkSceneBoundary`
    moment. When a scene has fewer frames than the web rule needs, as in test.vrt scene 2
    (924 frames against the rule's 925), it is the last frame there is: the
    `tryAdvanceAtEof` case. It does not wait for the decoder's end-of-stream signal; on
    vertex-core-1f's advice, a device that sends it late would otherwise stall every scene
    change.
  - **Jumps:**
    - Soft, for graph transitions (the web's softReset): release every held decoded frame
      without showing it, then `AMediaCodec_flush`, then feed the new scene from its keyframe.
    - Hard, for `player_jump_to_scene` (the web's public `seekToScene`): delete and recreate
      the decoder.
    - Because rule B waits for the last frame to latch and flush discards everything inside
      the decoder, no frame of the old scene can appear after a jump.
    - The pacing clock is anchored when the new keyframe is shown, so frame 1 follows one
      frame later. **Deliberate improvement over the web**, where with no sound frame 1 can
      follow the keyframe on the very next animation tick (vertex-core-1f, from reading
      `onFrame`; not observed in a browser).
    - Timestamps restart at 0 per scene. vertex-core-1f notes that steps 3 and 4 will need
      absolute times (`scene.start` plus n frames) for hotspot timing and for restarting
      the sound.
  - The screen keeps showing the last frame across jumps (`shown_any`), instead of going
    black until the new scene's first frame.
  - Per-scene counters moved into `reset_scene_playback()`, shared by `stop_codec()` and
    the soft jump.
  - New log line: "scene X first frame on screen N ms after the jump".
- JNI `nativeJumpToScene`, `VertexPlayerView.jumpToScene(id)`, and the demo option
  `--es scene <id>`. This is needed for testing, because the only way out of test.vrt's
  loop scene is a tap.

### Tested on the phone (Galaxy A15, the same as entries 4 to 10)

- Build clean, with no warnings.
- **test.vrt from the start, 14 s:** scene `aaa` looped 4 times. Each pass fed, released and
  latched 88 frames, with 0 dropped, 0 late, and 2936.6 to 2981.1 ms against the ideal
  2900.0 ms. The first frame of each new pass reached the screen 46.0, 92.1, 104.6 and
  117.9 ms after the jump. Frame 1 after one jump was 43.6 ms late: the decoder handed it
  over late.
- **test.vrt with `--es scene aad`, 44 s:**
  1. hard jump `aaa` → `aad`: first frame 158.1 ms after the jump;
  2. `aad`: 44 frames, 1491.4 ms (ideal 1433.3), 1 late frame;
  3. soft jump `aad` → `aab` through its complete edge: 117.2 ms;
  4. `aab`: all 924 frames, 0 dropped, 0 late, 31620.0 ms (ideal 30766.4 ms, 2.8% slow);
     it left through the short-scene path;
  5. soft jump `aab` → `aaa` through its complete edge: 85.5 ms;
  6. `aaa` looped 3 more times: 2960.1, 2985.0 and 3013.4 ms, with jumps of 101.6, 101.8
     and 126.1 ms.
- **HEVC, VP9 and AV1 (one looping scene each), 19 s each:** 2 passes each, every one 192
  frames with 0 dropped and 0 late, 7961.3 to 7993.6 ms against 7958.4 ms. The jump to the
  next pass took: HEVC 138.8 and 117.0 ms; VP9 126.7 and 127.0 ms; AV1 (software decoder)
  71.2 and 78.3 ms.
- **Screenshots** (in a separate run, because a screenshot disturbs timing): mid-`aab` and
  `aaa` after returning both look clean by eye. The alpha matte is correct in `aab`, with
  no corruption and nothing from another scene. Not measured against reference frames.

### The pause at every scene change

- At every jump, the old scene's last frame stays on screen until the new keyframe is
  decoded: **46 to 168 ms**, which is 1.5 to 5 frame times at 30 fps. This was the risk
  named before starting.
- The web hides it by drawing a cached picture of the new scene, made from the
  preview-picture bundle, at the moment of the jump. Android does not have that yet.
- Possible fixes, not made, for the user to decide:
  1. decode the bundle's picture for each scene once at load, and show it during the jump
     (web parity);
  2. other approaches, such as a second decoder, which are more code.
- I have not judged by eye whether the pause is noticeable on the phone.

### Still open

- The jump pause above.
- Absolute times for steps 3 and 4.
- A time-based backstop like the web's 1.5 s no-progress watchdog (step 7).
- Conditions, actions and links on complete edges (step 3).

## 2026-11-26, entry 12: how the web hides the jump pause (from vertex-core-1f), no code change

- The web's per-scene thumbnail is decoded from the preview-picture bundle. For version 6
  and 7 files that happens only after the whole file has downloaded, asynchronously, on a
  separate software-preferred decoder. Before that, jumps on the web show the same pause
  measured in entry 11.
- The bundle entries are byte-identical to each scene's keyframe in the stream
  (vertex-core-1f compared all four assets).
- **Anomaly reported by vertex-core-1f:** test_hevc.vrt's single bundle entry is 487,502
  bytes, the whole stream [740, 488242), not one keyframe. This looks like an oven
  packaging bug on the HEVC path. Bundle lengths should not be trusted.
- If the pause is to be hidden on Android, vertex-core-1f recommends decoding each scene's
  first access unit from the stream rather than the bundle. Costs to weigh:
  - one RGBA texture per scene: about 12 MB for test.vrt, and about 80 MB for a
    1080 × 1920 file with 10 scenes, unless only the reachable scenes are kept;
  - a second decoder instance at load, released afterwards.
- Waiting for the user's decision.

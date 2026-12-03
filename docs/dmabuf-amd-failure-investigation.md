# AMD DMA-BUF tester failure: 0.12.2 investigation

## Two distinct failures

The supplied log shows successful portal/PipeWire delivery of a single-plane
XRGB8888 buffer at 2560×1030, modifier `0x0200000000082305`. The VA-API RGB import
then fails and capture successfully renegotiates shared memory. No frame reaches
the video encoder. At the test deadline, flushing that unused encoder crashes.

Successful DMA-BUF delivery is not proof of successful VA-API import. Likewise,
one rejected modifier/source is not evidence that DMA-BUF is universally broken
on AMD, nor that this was a multi-plane failure.

## Crash confirmation

The official `Trophy-0.12.2-x86_64.AppImage` has SHA-256
`02d52a336a4d78543e00be266ed3acd237bd5c896f035152e07949bd60c7845a`.
Its bundled `libavcodec.so.63` matches both important offsets in the supplied
trace:

- `avcodec_send_frame` starts at `0x35ad10` (the trace returns at `+0xe7`).
- At the fault offset `0x638cce`, the instruction is `mov 0x28(%rax), %rax`.

The pinned FFmpeg 9.0.2 release source explains that instruction. In
`libavcodec/hw_base_encode.c`, `hw_base_encode_send_frame()` handles EOF by
reading `ctx->pic_end->pts` when `input_order <= decode_delay`. With no accepted
picture, `pic_end` is null. In the matching 64-bit picture structure, `pts` is at
offset `0x28`.

The FFmpeg source archive is pinned by `packaging/ffmpeg/build-ffmpeg.sh`:
SHA-256 `8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e`.
These addresses are investigation evidence, not runtime detection or warning
suppression rules.

### Application fix

- `FFmpegEncoder::flush()` returns already-buffered packets, but sends no EOF
  when the codec has accepted no frames.
- The tester independently skips encoder/decoder drainage when no frame was
  accepted. Import rejection or SHM fallback produces a result instead.
- Accepted, delayed inputs still flush and decode fully.

GPU-free regressions exercise the actual codec/worker control flow. They detect
the previous unwanted EOF and flush call, and verify that delayed encoded
pictures are retained. These checks do not pretend to reproduce an AMD driver.

## Import investigation

The previous single-plane adapter constructed an allocation size from
`pitch × visible height + offset`. That is not a valid general allocation-size
query, particularly for tiled/compressed surfaces with padding or metadata.
The adapter now uses the existing validated allocation description
(`fstat`, or the DMA-BUF size query where necessary), retaining the original
modifier, offsets, pitches and ownership.

The old message also discarded `av_hwframe_map()`'s return code. A failed map now
logs its numeric code/text, dimensions, DRM format, modifier, plane count,
allocation size, pitch and offset. No modifier filtering, driver override,
portal change or vendor-wide disablement is introduced.

**This does not establish the cause of the friend's import rejection.**
The Mesa 26.1.2 Gallium VA import code reviewed here does not directly consume
the descriptor's object-size field, so that correction alone must not be
presented as the explanation for this particular failure. FFmpeg may also try
legacy import after a rejected PRIME_2 attempt; its stderr can contain the
underlying libva status which is not present in the supplied Trophy log.

The modifier describes GFX12 tiling/DCC. Mesa's GFX12 RGB modifier plane-count
logic can legitimately return one plane, unlike older DCC layouts with separate
auxiliary planes. Do not invent a missing plane or strip the modifier.

Source references used for this comparison:

- [FFmpeg 9.0.2 archive](https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz)
- Mesa 26.1.2 `src/gallium/frontends/va/surface.c` (`surface_from_prime`)
- Mesa 26.1.2 `src/gallium/drivers/radeonsi/si_texture.c`
  (`si_get_dmabuf_modifier_planes`)

## Next targeted AMD check

Use a candidate containing the crash guard, not the original crashing 0.12.2
tester. Fully quit the existing Trophy, then run that candidate from a terminal,
capturing stderr as well as its normal log:

```sh
TROPHY_FFMPEG_VERBOSE=1 "/path/to/Trophy-testing.AppImage" 2>&1 | tee trophy-dmabuf-testing.log
```

Run the tester once against an animated, non-sensitive source. Preserve the full
startup and first import-failure messages, the result, GPU model, OS/kernel and
Mesa/libva versions. Logs can contain paths and window/game titles; redact them
before sharing publicly. The tester does not save captured video or audio.

For this comparison, do not change kernel flags, force a different modifier,
disable compression or restart portal/graphics services. A matching AMD retest
is still needed to establish whether import succeeds or which native rejection
remains.

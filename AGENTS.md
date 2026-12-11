# webutil for agents

Crystal shard: web pages rendered offscreen by WPE WebKit, frames out as
dma-bufs or pixels, input in. Linux only.

## Install and require

```yaml
dependencies:
  webutil:
    github: asekii-org/webutil
```

Needs `pkg-config`, a C compiler and the development packages of WPE
WebKit (>= 2.48, with the WPE Platform API: `wpe-webkit-2.0`,
`wpe-platform-2.0`), `egl` and `libdrm`. `require "webutil"`; everything
is under `WebUtil`.

## API

- `WebUtil::View.new(width, height, scale = 1.0, data_dir = nil, focused = false)`;
  raises `WebUtil::Error` when WebKit cannot start. Sizes and coordinates
  are CSS pixels; frames are `width * scale` × `height * scale`.
- Loop: `wait(timeout = nil) : Bool` (fiber-friendly), or poll `fd` and `drain`; then
  `each_event { |e| }` and `frame : Dmabuf | Pixels | Nil`.
- `evaluate(script) { |JSON::Any | Error| }`: the block runs inside
  `each_event`; nothing happens until it is called.
- Input: `pointer_move/down/up(x, y, button, mods)`, `click`,
  `pointer_leave`, `scroll(x, y, dx, dy, precise)` (positive = right and
  down; wheel steps, or CSS pixels when *precise*), `key_down/key_up/press`
  (`Key` enum or `Char`), `type(text)`, `focused=`.
- Full list in `README.md` ("API").

## Gotchas

- Take every frame (`#frame`): WebKit renders the next one only after the
  previous was taken. A frame's fds or bytes stay valid until the next
  `#frame` or `#close`; do not close the fds.
- `WebUtil.cpu = true` must come before the first view (raises after);
  without a GPU render node frames are `Pixels` anyway. `Pixels` are
  premultiplied BGRA (`AR24`); `Dmabuf` frames are usually `XR24` with a
  vendor modifier and several planes (compression metadata).
- The first frame of a page can be fully transparent.
- `damage` is nil (whole frame) unless WebKit reports damage.
- WebKit refuses blocked ports (e.g. `:1`) silently: no `LoadFailed`.
- After `LoadFailed` WebKit shows its error page: another `Started` …
  `Finished` follows.
- A view is used from one thread at a time; views of any number of
  threads share one engine thread.

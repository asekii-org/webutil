# webutil

Web pages for Crystal, rendered offscreen by WPE WebKit. A `View` loads
addresses or HTML, takes pointer and keyboard input, runs scripts and hands
out each rendered frame: Linux dma-bufs straight from the GPU, ready to
import into OpenGL or Vulkan without a copy, or BGRA pixels when rendering
on the CPU.

Linux only.

## Installation

Add the dependency to your `shard.yml`:

```yaml
dependencies:
  webutil:
    github: asekii-org/webutil
```

System libraries: WPE WebKit 2.48 or later built with the WPE Platform API
(`wpe-webkit-2.0`, `wpe-platform-2.0`), `egl` and `libdrm`, with their
development headers and `pkg-config`. A C compiler builds the shard's C
part the first time a program links (`CC` picks the compiler).

## Usage

```crystal
require "webutil"

view = WebUtil::View.new(800, 600, scale: 2.0, focused: true)
view.load("https://crystal-lang.org")

loop do
  view.wait # until an event or a frame arrives
  view.each_event do |event|
    case event
    when WebUtil::TitleChanged  then puts event.title
    when WebUtil::CursorChanged then set_cursor(event.cursor)
    end
  end
  case frame = view.frame
  when WebUtil::Dmabuf then import(frame) # 1600 × 1200 device pixels
  when WebUtil::Pixels then upload(frame.bytes, frame.stride)
  end
end
```

Input goes in CSS pixels:

```crystal
view.click(120, 40)
view.type("hello")
view.press(WebUtil::Key::Enter)
view.scroll(400, 300, 0, 3) # three wheel steps down
view.evaluate("document.title") { |result| p result }
```

`View#fd` becomes readable when something arrives, for hosts that run
their own poll loop instead of `#wait`: call `#drain` when it does, then
take events and the frame.

### API

- `WebUtil.cpu = true`: render every view on the CPU into memory
  (`Pixels` frames); set it before the first view.
- `WebUtil::View.new(width, height, scale = 1.0, data_dir = nil, focused = false)`:
  *data_dir* keeps cookies, storage and the cache; nil keeps them in memory.
  - Pages: `load(uri)`, `load_html(html, base_uri = nil)`, `reload`,
    `stop`, `back`, `forward`, `resize(width, height, scale)`.
  - State: `title`, `uri`, `progress`, `loading?`, `can_go_back?`,
    `can_go_forward?`, `width`, `height`, `scale`.
  - Input: `pointer_move`, `pointer_down`, `pointer_up`, `click`,
    `pointer_leave`, `scroll(x, y, dx, dy, precise = false)`, `key_down`,
    `key_up`, `press` (a `Key` or a `Char`), `type(text)`, `focused=`;
    `Mods` flags and `Button` go with them.
  - Scripts: `evaluate(script) { |result : JSON::Any | Error| }`.
  - Output: `frame : Frame?` (`Dmabuf` with `fourcc`, `modifier`,
    `planes`; `Pixels` with `bytes`, `stride`; both with `width`,
    `height`, `damage`), `each_event { |event| }`, `wait(timeout)`, `fd`, `drain`.
  - `close`, `closed?`.
- Events: `TitleChanged`, `UriChanged`, `LoadChanged(LoadState)`,
  `LoadFailed`, `ProgressChanged`, `CursorChanged`, `HistoryChanged`,
  `Crashed(CrashReason)`, `CloseRequested`.

A frame stays valid until the view hands out the next one or closes; the
page renders its next frame only after the previous one was taken.

## License

MIT

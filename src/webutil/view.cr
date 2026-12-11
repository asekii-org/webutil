require "json"
require "uri"

module WebUtil
  # A web page rendered offscreen: it loads addresses or HTML, takes
  # pointer and keyboard input, and hands out each rendered `Frame`.
  #
  # ```
  # view = WebUtil::View.new(800, 600)
  # view.load("https://crystal-lang.org")
  # loop do
  #   view.wait
  #   view.each_event { |event| p event }
  #   case frame = view.frame
  #   when WebUtil::Dmabuf then import(frame)
  #   when WebUtil::Pixels then upload(frame.bytes)
  #   end
  # end
  # ```
  #
  # Sizes and coordinates are CSS pixels; frames are *scale* times larger.
  # The page renders its next frame only after the previous one was taken
  # with `#frame`. A view is used from one thread at a time.
  class View
    getter width : Int32
    getter height : Int32
    getter scale : Float64

    @view : LibWeb::View
    @io : IO::FileDescriptor
    @scripts = {} of Int64 => (JSON::Any | Error) ->
    @next_script = 0_i64

    # Opens a blank page of *width* × *height* CSS pixels drawn at *scale*.
    #
    # *data_dir* keeps cookies, storage and the cache there, shared by
    # every view of the same directory; nil keeps them in memory, shared
    # by every view without one, until the program ends. *focused* gives
    # the page the keyboard focus at once.
    #
    # Raises `Error` when WebKit cannot start.
    def initialize(@width : Int32, @height : Int32, @scale : Float64 = 1.0, data_dir : String | Path? = nil,
                   focused : Bool = false)
      err = Bytes.new(LibWeb::ERRLEN)
      @view = LibWeb.wu_view_new(@width, @height, @scale, data_dir.try(&.to_s.to_unsafe) || Pointer(UInt8).null, focused ? 1 : 0, err)
      raise Error.new(WebUtil.message(err)) if @view.null?
      fd = LibWeb.wu_view_fd(@view)
      @io = IO::FileDescriptor.new(fd)
      IO::FileDescriptor.set_blocking(fd, false)
    end

    # Loads *uri*.
    def load(uri : String | URI) : Nil
      LibWeb.wu_view_load_uri(view, uri.to_s)
    end

    # Shows *html*; relative links resolve against *base_uri*.
    def load_html(html : String, base_uri : String | URI? = nil) : Nil
      LibWeb.wu_view_load_html(view, html, base_uri.try(&.to_s.to_unsafe) || Pointer(UInt8).null)
    end

    def reload : Nil
      LibWeb.wu_view_reload(view)
    end

    # Stops the current load.
    def stop : Nil
      LibWeb.wu_view_stop(view)
    end

    # Goes back one page in the history.
    def back : Nil
      LibWeb.wu_view_go_back(view)
    end

    # Goes forward one page in the history.
    def forward : Nil
      LibWeb.wu_view_go_forward(view)
    end

    # Resizes the page to *width* × *height* CSS pixels drawn at *scale*.
    def resize(width : Int32, height : Int32, scale : Float64 = @scale) : Nil
      @width, @height, @scale = width, height, scale
      LibWeb.wu_view_resize(view, width, height, scale)
    end

    # Returns the page's title; empty without one.
    def title : String
      WebUtil.take(LibWeb.wu_view_title(view)) || ""
    end

    # Returns the address shown; empty before the first load.
    def uri : String
      WebUtil.take(LibWeb.wu_view_uri(view)) || ""
    end

    # Returns the estimated progress of the current load, from 0.0 to 1.0.
    def progress : Float64
      state.progress
    end

    # Returns true while a page loads.
    def loading? : Bool
      state.loading != 0
    end

    # Returns true when `#back` has a page to go to.
    def can_go_back? : Bool
      state.can_go_back != 0
    end

    # Returns true when `#forward` has a page to go to.
    def can_go_forward? : Bool
      state.can_go_forward != 0
    end

    # Moves the pointer to *x*, *y*; it enters the page on its first move.
    def pointer_move(x : Number, y : Number, mods : Mods = Mods::None) : Nil
      LibWeb.wu_view_pointer_move(view, x.to_f, y.to_f, mods.value)
    end

    # Presses *button* at *x*, *y*; quick presses at one place count as a
    # double or triple click.
    def pointer_down(x : Number, y : Number, button : Button = Button::Primary, mods : Mods = Mods::None) : Nil
      LibWeb.wu_view_pointer_down(view, x.to_f, y.to_f, button.value, mods.value)
    end

    # Releases *button* at *x*, *y*.
    def pointer_up(x : Number, y : Number, button : Button = Button::Primary, mods : Mods = Mods::None) : Nil
      LibWeb.wu_view_pointer_up(view, x.to_f, y.to_f, button.value, mods.value)
    end

    # Presses and releases *button* at *x*, *y*.
    def click(x : Number, y : Number, button : Button = Button::Primary, mods : Mods = Mods::None) : Nil
      pointer_down(x, y, button, mods)
      pointer_up(x, y, button, mods)
    end

    # Takes the pointer off the page.
    def pointer_leave(mods : Mods = Mods::None) : Nil
      LibWeb.wu_view_pointer_leave(view, mods.value)
    end

    # Scrolls at *x*, *y* by *dx*, *dy*, positive towards the right and
    # the bottom: wheel steps, or CSS pixels when *precise* (touchpads).
    def scroll(x : Number, y : Number, dx : Number, dy : Number, precise : Bool = false, mods : Mods = Mods::None) : Nil
      LibWeb.wu_view_scroll(view, x.to_f, y.to_f, dx.to_f, dy.to_f, precise ? 1 : 0, mods.value)
    end

    # Presses *key*.
    def key_down(key : Key | Char, mods : Mods = Mods::None) : Nil
      LibWeb.wu_view_key(view, 1, keysym(key), mods.value)
    end

    # Releases *key*.
    def key_up(key : Key | Char, mods : Mods = Mods::None) : Nil
      LibWeb.wu_view_key(view, 0, keysym(key), mods.value)
    end

    # Presses and releases *key*.
    def press(key : Key | Char, mods : Mods = Mods::None) : Nil
      key_down(key, mods)
      key_up(key, mods)
    end

    # Types *text* one character at a time.
    def type(text : String) : Nil
      text.each_char { |char| press(char) }
    end

    # Gives the page the keyboard focus, or takes it away.
    def focused=(focused : Bool) : Bool
      LibWeb.wu_view_focus(view, focused ? 1 : 0)
      focused
    end

    # Runs *script* in the page and calls *block* with its result as JSON,
    # or an `Error` when it throws; `undefined` gives JSON `null`. The block
    # runs from `#each_event`.
    def evaluate(script : String, &block : JSON::Any | Error ->) : Nil
      id = @next_script += 1
      @scripts[id] = block
      LibWeb.wu_view_evaluate(view, script, id)
    end

    # Takes the newest rendered frame; nil when none was rendered since
    # the last call.
    def frame : Frame?
      return if closed?
      return if LibWeb.wu_view_frame(@view, out frame) == 0
      Frame.from(frame)
    end

    # Yields each event that arrived since the last call, oldest first, and
    # runs the blocks of finished `#evaluate` calls.
    def each_event(& : Event ->) : Nil
      return if closed?
      while LibWeb.wu_view_next_event(@view, out ev) != 0
        text = WebUtil.take(ev.text) || ""
        text2 = WebUtil.take(ev.text2) || ""
        if ev.type == LibWeb::EV_SCRIPT
          finish_script(ev.id, ev.code == 0 ? JSON.parse(text) : Error.new(text2))
        elsif event = to_event(ev, text, text2)
          yield event
        end
      end
    end

    # Waits until an event or a frame arrives, at most *timeout*; returns
    # false when the time ran out. Other fibers run meanwhile.
    def wait(timeout : Time::Span? = nil) : Bool
      return false if closed?
      @io.read_timeout = timeout
      buf = uninitialized UInt8[8]
      @io.read(buf.to_slice)
      true
    rescue IO::TimeoutError
      false
    end

    # Returns the descriptor that becomes readable when an event or a frame
    # arrives, for a host's own poll loop: call `#drain` when it is, then
    # `#each_event` and `#frame`.
    def fd : Int32
      @io.fd
    end

    # Clears the readiness of `#fd` without waiting; `#wait` does it itself.
    def drain : Nil
      return if closed?
      buf = uninitialized UInt8[8]
      LibC.read(@io.fd, buf.to_unsafe, 8)
    end

    # Closes the page; its frames become invalid.
    def close : Nil
      return if closed?
      LibWeb.wu_view_close(@view)
      @view = LibWeb::View.null
      @io.close
      @scripts.clear
    end

    def closed? : Bool
      @view.null?
    end

    def finalize
      close
    end

    private def view : LibWeb::View
      raise Error.new("view is closed") if closed?
      @view
    end

    private def keysym(key : Key | Char) : UInt32
      key.is_a?(Key) ? key.value : Key.keysym(key)
    end

    private def state : LibWeb::State
      LibWeb.wu_view_state(view, out state)
      state
    end

    private def to_event(ev : LibWeb::Event, text : String, text2 : String) : Event?
      case ev.type
      when LibWeb::EV_TITLE       then TitleChanged.new(text)
      when LibWeb::EV_URI         then UriChanged.new(text)
      when LibWeb::EV_LOAD        then LoadChanged.new(LoadState.new(ev.code))
      when LibWeb::EV_LOAD_FAILED then LoadFailed.new(text, text2, LoadState.new(ev.code))
      when LibWeb::EV_PROGRESS    then ProgressChanged.new(ev.value)
      when LibWeb::EV_CURSOR      then CursorChanged.new(text)
      when LibWeb::EV_CRASHED     then Crashed.new(CrashReason.from_value?(ev.code) || CrashReason::Crashed)
      when LibWeb::EV_CLOSE       then CloseRequested.new
      when LibWeb::EV_HISTORY     then HistoryChanged.new(ev.code.bit(0) != 0, ev.code.bit(1) != 0)
      end
    end

    private def finish_script(id : Int64, result : JSON::Any | Error) : Nil
      @scripts.delete(id).try &.call(result)
    end
  end
end

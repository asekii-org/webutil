module WebUtil
  # :nodoc:
  # Binds ext/web.c, compiled when the program links.
  @[::Link(ldflags: "`sh #{__DIR__}/../../ext/build.sh`")]
  lib LibWeb
    ERRLEN     = 256
    MAX_DAMAGE =  32

    FRAME_NONE   = 0
    FRAME_DMABUF = 1
    FRAME_PIXELS = 2

    EV_TITLE       =  1
    EV_URI         =  2
    EV_LOAD        =  3
    EV_LOAD_FAILED =  4
    EV_PROGRESS    =  5
    EV_CURSOR      =  6
    EV_CRASHED     =  7
    EV_CLOSE       =  8
    EV_SCRIPT      =  9
    EV_HISTORY     = 10

    struct Frame
      kind : Int32
      width : Int32
      height : Int32
      fourcc : UInt32
      planes : Int32
      fd : StaticArray(Int32, 4)
      offset : StaticArray(UInt32, 4)
      stride : StaticArray(UInt32, 4)
      modifier : UInt64
      pixels : UInt8*
      size : UInt64
      damage_count : Int32
      damage : StaticArray(Int32, 128)
    end

    struct Event
      type : Int32
      code : Int32
      value : Float64
      id : Int64
      text : UInt8*
      text2 : UInt8*
    end

    struct State
      progress : Float64
      loading : Int32
      can_go_back : Int32
      can_go_forward : Int32
    end

    alias View = Void*

    fun wu_free(p : Void*) : Void
    fun wu_set_cpu(cpu : Int32) : Int32
    fun wu_view_new(width : Int32, height : Int32, scale : Float64, data_dir : UInt8*, focused : Int32, err : UInt8*) : View
    fun wu_view_fd(v : View) : Int32
    fun wu_view_close(v : View) : Void
    fun wu_view_load_uri(v : View, uri : UInt8*) : Void
    fun wu_view_load_html(v : View, html : UInt8*, base : UInt8*) : Void
    fun wu_view_reload(v : View) : Void
    fun wu_view_stop(v : View) : Void
    fun wu_view_go_back(v : View) : Void
    fun wu_view_go_forward(v : View) : Void
    fun wu_view_resize(v : View, width : Int32, height : Int32, scale : Float64) : Void
    fun wu_view_pointer_move(v : View, x : Float64, y : Float64, mods : Int32) : Void
    fun wu_view_pointer_down(v : View, x : Float64, y : Float64, button : Int32, mods : Int32) : Void
    fun wu_view_pointer_up(v : View, x : Float64, y : Float64, button : Int32, mods : Int32) : Void
    fun wu_view_pointer_leave(v : View, mods : Int32) : Void
    fun wu_view_scroll(v : View, x : Float64, y : Float64, dx : Float64, dy : Float64, precise : Int32, mods : Int32) : Void
    fun wu_view_key(v : View, down : Int32, keyval : UInt32, mods : Int32) : Void
    fun wu_view_focus(v : View, focused : Int32) : Void
    fun wu_view_evaluate(v : View, script : UInt8*, id : Int64) : Void
    fun wu_view_state(v : View, state : State*) : Void
    fun wu_view_title(v : View) : UInt8*
    fun wu_view_uri(v : View) : UInt8*
    fun wu_view_next_event(v : View, ev : Event*) : Int32
    fun wu_view_frame(v : View, frame : Frame*) : Int32
  end

  # :nodoc:
  def self.message(err : Bytes) : String
    String.new(err.to_unsafe)
  end

  # :nodoc:
  # Returns *ptr* as a string and frees it; nil for a null pointer.
  def self.take(ptr : UInt8*) : String?
    return if ptr.null?
    String.new(ptr).tap { LibWeb.wu_free(ptr.as(Void*)) }
  end
end

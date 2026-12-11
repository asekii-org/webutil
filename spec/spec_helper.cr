require "spec"
require "../src/webutil"

WebUtil.cpu = true

# Waits on *view* until *block* returns true, adding its events to *events*
# and, unless *frames* is false, taking its frames as a host would.
def wait_for(view : WebUtil::View, limit : Time::Span = 10.seconds, frames : Bool = true,
             events : Array(WebUtil::Event)? = nil, & : -> Bool) : Nil
  deadline = Time.instant + limit
  until yield
    raise "timed out" if Time.instant > deadline
    view.wait(50.milliseconds)
    view.each_event { |event| events.try &.push(event) }
    view.frame if frames
  end
end

# Returns the value of *script* run in *view*.
def eval(view : WebUtil::View, script : String) : JSON::Any
  result = nil
  view.evaluate(script) { |value| result = value }
  wait_for(view) { !result.nil? }
  result.as(JSON::Any)
end

# Loads *html* into *view*, relative to *base_uri*, and waits until it
# finished loading.
def show(view : WebUtil::View, html : String, base_uri : String? = nil) : Nil
  finished = false
  view.load_html(html, base_uri)
  deadline = Time.instant + 10.seconds
  until finished
    raise "timed out" if Time.instant > deadline
    view.wait(50.milliseconds)
    view.each_event { |event| finished = true if event.is_a?(WebUtil::LoadChanged) && event.state.finished? }
  end
end

# Returns the next frame of *view* holding pixels that are not all clear.
def painted_frame(view : WebUtil::View) : WebUtil::Pixels
  frame = nil
  wait_for(view, frames: false) do
    if (f = view.frame).is_a?(WebUtil::Pixels) && f.bytes.any? { |b| b != 0 }
      frame = f
    end
    !frame.nil?
  end
  frame.as(WebUtil::Pixels)
end

# Returns the BGRA of the pixel at *x*, *y* of *frame*.
def pixel(frame : WebUtil::Pixels, x : Int32, y : Int32) : {UInt8, UInt8, UInt8, UInt8}
  i = y * frame.stride + x * 4
  {frame.bytes[i], frame.bytes[i + 1], frame.bytes[i + 2], frame.bytes[i + 3]}
end

require "file_utils"
require "./spec_helper"

describe WebUtil::View do
  it "reports the title and address" do
    view = WebUtil::View.new(200, 100)
    view.load_html("<title>Hello</title>")
    wait_for(view) { view.title == "Hello" }
    view.uri.should eq("about:blank")
    view.close
  end

  it "takes a data directory and a base address that may be nil" do
    dir = File.tempname("webutil")
    data_dir : String? = dir
    base : String? = "https://example.com/a/"
    view = WebUtil::View.new(200, 100, data_dir: data_dir)
    show(view, %(<a id="l" href="b">b</a>), base)
    view.uri.should eq("https://example.com/a/")
    eval(view, "document.getElementById('l').href").should eq(JSON::Any.new("https://example.com/a/b"))
    view.close
    nothing : String? = nil
    WebUtil::View.new(10, 10, data_dir: nothing).tap(&.load_html("", nothing)).close
  ensure
    FileUtils.rm_rf(dir) if dir
  end

  it "evaluates scripts" do
    view = WebUtil::View.new(200, 100)
    show(view, "<title>T</title>")
    eval(view, "[document.title, 1 + 2]").should eq(JSON.parse(%(["T",3])))
    eval(view, "undefined").raw.should be_nil
    error = nil
    view.evaluate("throw new Error('boom')") { |value| error = value }
    wait_for(view) { !error.nil? }
    error.should be_a(WebUtil::Error)
    view.close
  end

  it "hands out pixels at its scale" do
    view = WebUtil::View.new(160, 100, scale: 2.0)
    show(view, "<body style='margin:0;background:#f00'>")
    frame = painted_frame(view)
    {frame.width, frame.height}.should eq({320, 200})
    pixel(frame, 160, 100).should eq({0_u8, 0_u8, 255_u8, 255_u8})
    view.close
  end

  it "resizes" do
    view = WebUtil::View.new(100, 100)
    show(view, "<body style='background:#00f'>")
    painted_frame(view)
    view.resize(150, 80)
    wait_for(view, frames: false) { (f = view.frame) ? f.width == 150 && f.height == 80 : false }
    eval(view, "innerWidth").as_i.should eq(150)
    view.close
  end

  it "takes clicks and typing" do
    view = WebUtil::View.new(200, 100, focused: true)
    show(view, "<body style='margin:0'><input id=i style='width:200px;height:100px' onclick='document.title=\"clicked\"'>")
    view.click(50, 50)
    wait_for(view) { view.title == "clicked" }
    view.type("hi")
    view.press(WebUtil::Key::Backspace)
    view.type("o!")
    wait_for(view) { eval(view, "document.getElementById('i').value").as_s == "ho!" }
    view.close
  end

  it "scrolls" do
    view = WebUtil::View.new(200, 100)
    show(view, "<body style='height:5000px;background:#0f0'>")
    painted_frame(view)
    view.scroll(50, 50, 0, 120, precise: true)
    wait_for(view) { eval(view, "scrollY").as_f > 0 }
    view.close
  end

  it "goes back and forward" do
    view = WebUtil::View.new(200, 100)
    view.load("data:text/html,<title>one</title>")
    wait_for(view) { view.title == "one" }
    view.load("data:text/html,<title>two</title>")
    wait_for(view) { view.title == "two" && view.can_go_back? }
    view.back
    wait_for(view) { view.title == "one" && view.can_go_forward? }
    view.forward
    wait_for(view) { view.title == "two" }
    view.close
  end

  it "reports failed loads" do
    view = WebUtil::View.new(200, 100)
    events = [] of WebUtil::Event
    view.load("https://nonexistent.invalid/")
    wait_for(view, events: events) { events.any?(WebUtil::LoadFailed) }
    events.compact_map(&.as?(WebUtil::LoadFailed)).first.uri.should eq("https://nonexistent.invalid/")
    view.close
  end

  it "raises once closed" do
    view = WebUtil::View.new(200, 100)
    view.close
    view.closed?.should be_true
    view.frame.should be_nil
    expect_raises(WebUtil::Error) { view.load("about:blank") }
  end
end

describe WebUtil do
  it "refuses cpu after the first view" do
    expect_raises(WebUtil::Error) { WebUtil.cpu = false }
  end
end

describe WebUtil::Key do
  it "maps characters to keysyms" do
    WebUtil::Key.keysym('a').should eq(0x61)
    WebUtil::Key.keysym('\n').should eq(WebUtil::Key::Enter.value)
    WebUtil::Key.keysym('€').should eq(0x010020ac)
  end
end

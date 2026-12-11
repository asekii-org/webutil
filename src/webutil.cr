require "./webutil/lib"
require "./webutil/input"
require "./webutil/frame"
require "./webutil/events"
require "./webutil/view"

# Renders web pages offscreen with WPE WebKit, handing out frames as GPU
# dma-bufs or pixels and taking pointer and keyboard input.
module WebUtil
  VERSION = {{ `shards version "#{__DIR__}"`.chomp.stringify }}

  # Raised when WebKit cannot start, a view is closed or a script throws.
  class Error < Exception
  end

  # Renders every view on the CPU into memory when *cpu*: `View#frame`
  # then hands out `Pixels` instead of `Dmabuf`s. Set it before the first
  # view; raises `Error` after.
  def self.cpu=(cpu : Bool) : Bool
    raise Error.new("set WebUtil.cpu before the first view") if LibWeb.wu_set_cpu(cpu ? 1 : 0) == 0
    cpu
  end
end

module WebUtil
  # A rendered page, as `Dmabuf` from the GPU or `Pixels` in memory.
  #
  # A frame belongs to the `View` that returned it: its descriptors or
  # bytes stay valid until the view hands out the next frame or closes.
  # Import or copy it before then; do not close the descriptors.
  abstract struct Frame
    # A rectangle in frame pixels.
    record Rect, x : Int32, y : Int32, width : Int32, height : Int32

    # Returns the width in device pixels: the view's width times its scale.
    getter width : Int32
    # Returns the height in device pixels.
    getter height : Int32
    # Returns the parts that changed since the previous frame, nil when
    # all of it may have.
    getter damage : Array(Rect)?

    # :nodoc:
    def initialize(frame : LibWeb::Frame)
      @width = frame.width
      @height = frame.height
      @damage = if frame.damage_count < 0
                  nil
                else
                  Array(Rect).new(frame.damage_count) do |i|
                    Rect.new(frame.damage[i * 4], frame.damage[i * 4 + 1], frame.damage[i * 4 + 2], frame.damage[i * 4 + 3])
                  end
                end
    end

    # :nodoc:
    def self.from(frame : LibWeb::Frame) : Frame?
      case frame.kind
      when LibWeb::FRAME_DMABUF then Dmabuf.new(frame)
      when LibWeb::FRAME_PIXELS then Pixels.new(frame)
      end
    end
  end

  # A frame in GPU memory, handed over as Linux dma-buf descriptors to
  # import into a graphics API without a copy.
  struct Dmabuf < Frame
    # The modifier that says none is given: the driver's default layout.
    INVALID_MODIFIER = 0x00ffffffffffffff_u64
    # The modifier of a plain row-by-row layout.
    LINEAR_MODIFIER = 0_u64

    # One plane: its descriptor, and its offset and row stride in bytes.
    record Plane, fd : Int32, offset : UInt32, stride : UInt32

    # Returns the DRM fourcc of the pixel format, such as `XR24`.
    getter fourcc : UInt32
    # Returns the DRM format modifier of the layout.
    getter modifier : UInt64
    getter planes : Array(Plane)

    # :nodoc:
    def initialize(frame : LibWeb::Frame)
      super
      @fourcc = frame.fourcc
      @modifier = frame.modifier
      @planes = Array(Plane).new(frame.planes) { |i| Plane.new(frame.fd[i], frame.offset[i], frame.stride[i]) }
    end
  end

  # A frame in memory: premultiplied BGRA rows, 4 bytes a pixel
  # (DRM `AR24`), each `#stride` bytes long.
  struct Pixels < Frame
    getter bytes : Bytes
    # Returns the length of a row in bytes.
    getter stride : Int32

    # :nodoc:
    def initialize(frame : LibWeb::Frame)
      super
      @bytes = Bytes.new(frame.pixels, frame.size, read_only: true)
      @stride = frame.stride[0].to_i32
    end
  end
end

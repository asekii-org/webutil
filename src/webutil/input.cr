module WebUtil
  # Keyboard modifiers held during an input event.
  @[Flags]
  enum Mods : Int32
    Control  =  1
    Shift    =  2
    Alt      =  4
    Meta     =  8
    CapsLock = 16
  end

  # A mouse button.
  enum Button : Int32
    Primary   = 1
    Middle    = 2
    Secondary = 3
    Back      = 8
    Forward   = 9
  end

  # A key without a character of its own, by its X11 keysym.
  enum Key : UInt32
    Backspace    = 0xff08
    Tab          = 0xff09
    Enter        = 0xff0d
    Escape       = 0xff1b
    Delete       = 0xffff
    Home         = 0xff50
    Left         = 0xff51
    Up           = 0xff52
    Right        = 0xff53
    Down         = 0xff54
    PageUp       = 0xff55
    PageDown     = 0xff56
    End          = 0xff57
    Insert       = 0xff63
    Menu         = 0xff67
    F1           = 0xffbe
    F2           = 0xffbf
    F3           = 0xffc0
    F4           = 0xffc1
    F5           = 0xffc2
    F6           = 0xffc3
    F7           = 0xffc4
    F8           = 0xffc5
    F9           = 0xffc6
    F10          = 0xffc7
    F11          = 0xffc8
    F12          = 0xffc9
    ShiftLeft    = 0xffe1
    ShiftRight   = 0xffe2
    ControlLeft  = 0xffe3
    ControlRight = 0xffe4
    CapsLock     = 0xffe5
    AltLeft      = 0xffe9
    AltRight     = 0xffea
    MetaLeft     = 0xffeb
    MetaRight    = 0xffec

    # Returns the keysym of *char*: `Enter`, `Tab` and `Backspace` for
    # their control characters, else the character's own.
    def self.keysym(char : Char) : UInt32
      case char
      when '\n', '\r' then Enter.value
      when '\t'       then Tab.value
      when '\b'       then Backspace.value
      when '\e'       then Escape.value
      else
        char.ord < 0x100 ? char.ord.to_u32 : 0x01000000_u32 | char.ord
      end
    end
  end
end

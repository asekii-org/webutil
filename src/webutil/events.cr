module WebUtil
  # What a `View` reports, drained with `View#each_event`.
  abstract struct Event
  end

  # The page's title changed.
  record TitleChanged < Event, title : String

  # The view shows another address.
  record UriChanged < Event, uri : String

  # How far a load has come.
  enum LoadState
    Started
    Redirected
    Committed
    Finished
  end

  # A load moved on to *state*.
  record LoadChanged < Event, state : LoadState

  # A load of *uri* failed at *state*; a failed load still ends with
  # `LoadChanged` `Finished`.
  record LoadFailed < Event, uri : String, message : String, state : LoadState

  # The estimated progress of a load, from 0.0 to 1.0.
  record ProgressChanged < Event, progress : Float64

  # The page asks for another pointer shape, by its CSS cursor name such as
  # `pointer` or `text`.
  record CursorChanged < Event, cursor : String

  # Whether `View#back` and `View#forward` have somewhere to go.
  record HistoryChanged < Event, can_go_back : Bool, can_go_forward : Bool do
    def can_go_back? : Bool
      can_go_back
    end

    def can_go_forward? : Bool
      can_go_forward
    end
  end

  # Why the page's process ended.
  enum CrashReason
    Crashed
    ExceededMemory
    Terminated
  end

  # The page's process ended; `View#reload` starts a new one.
  record Crashed < Event, reason : CrashReason

  # The page called `window.close()`.
  record CloseRequested < Event
end

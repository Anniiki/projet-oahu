# Display queue completion

## Invariants

- Before resizing, changing modes, moving between monitors, calling Reset
  or destroying the device, enqueue a fresh signal on the direct queue
  even if no slot is active. Check the removal reason and completed value.
  Wait up to 10 s for the private event, or 5 s during destruction.
  Measured waits reached 3.4 s, so a one-second limit would have turned
  this delay into a display failure. The limit covers neither driver
  calls nor Release. It cannot prove physical display or completion of
  internal work on another D3D9On12 queue.
- In classic mode, after Unwrap, retain the surface and its resources
  before Execute. Return carries the copy value. If Signal fails,
  teardown may return the surface with the new confirmed value.
  In streaming mode, return the borrowed slot before dropping its
  references. Release the resolve target after draining. The underlying
  D3D9 device remains borrowed. Never dereference it after its final
  reference is gone. Slot references cover the outstanding return.
- A timeout, sentinel value, early wake, unconfirmed return or device
  loss prevents normal resumption. If completion remains uncertain,
  keep the context until process exit. The HWND style can still be
  restored without another DXGI mode call. This deliberate leak is
  confined to the failed context. Diagnostic readback also retains its
  destination if submission is uncertain.

# Pan and tilt over ONVIF

For the Indoor Cam 2K Pan & Tilt (T8410P). **Tested on one camera:**
relative moves in all four directions, continuous move with Stop, and position status,
using `onvif-zeep-async` 4.3.0, the library Home Assistant uses. Absolute moves and
saved positions have only run against an imitated motor.

The ONVIF service offers pan and tilt when the optional motor module has started on
this boot, that is when its socket `/tmp/eufy-ptz/control` exists. The module comes from the
[`pan-tilt` branch of rossiniscarface's fork](https://github.com/rossiniscarface/eufy-2k-enhanced/tree/pan-tilt),
which also changes the firmware image (a start hook). Without the module, ONVIF
behaves as before and does not advertise pan and tilt.

## Adding it to a camera that already runs the base firmware

1. `./eufyctl update CAMERA` writes an image with the start hook. If ONVIF is on, it
   also replaces the ONVIF package with this one.
2. `./eufyctl ptz CAMERA enable --apply`, then `./eufyctl reboot CAMERA --apply`
3. Check the motor by itself: `./eufyctl ptz CAMERA right`
4. `./eufyctl onvif CAMERA` should say that pan and tilt is offered. If ONVIF is off:
   `enable --apply`.
5. In Home Assistant, reload the ONVIF integration.

The fork's HomeKit bridge starts too. It does not need to be paired.

## Home Assistant

```yaml
action: onvif.ptz
target:
  entity_id: camera.YOUR_CAMERA
data:
  move_mode: RelativeMove
  pan: RIGHT        # or LEFT; tilt: UP or DOWN
  distance: 0.03
```

- `distance` is a share of the whole travel: 0.01 is about 3.5 degrees of pan, or
  7.5 of the 750 motor steps of tilt.
- `AbsoluteMove` runs from -1 (left, down) to 1 (right, up); 0 is the middle.
- `ContinuousMove` heads for the end of the travel until Stop, which Home Assistant
  sends after `continuous_duration`. The motor has one speed, so speed is ignored. If
  Stop is lost, the move ends at the motor module's limits. With pan and tilt together,
  tilt goes first.
- `GotoPreset` takes the number of a position saved with `./eufyctl ptz CAMERA save "Door" --apply`.
  Reload the integration after saving one. ONVIF clients cannot save or remove positions.
- Use H.264 for RTSP: Home Assistant reads profiles through Media1, which this service
  refuses while the camera streams HEVC.

## Safety

Requests need the RTSP login, as for the rest of ONVIF. Moves go to the module as
checked numbers over a root-only local socket; upstream's shell commands for pan and
tilt are compiled out. A parked or busy lens, or a module that does not answer,
returns a fault and nothing moves.

## Tests

`installer/tests/onvif_ptz_test.py` runs the real HTTP front end, CGI and config
conversion natively against an imitated motor.

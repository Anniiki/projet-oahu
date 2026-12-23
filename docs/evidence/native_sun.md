# Sunlight and ground shadows

## Where to look

The [building example](native_spot_scenery.md) uses the sector page
loader. Open ground can darken under buildings and placed scenery.
The [driving sample](native_driving_client.md) still uses a fixed zone
and does not load these pages. The example is the `scenery_warp_test`
program. Its default run draws synthetic shapes only. Real scenery appears
when it receives a local game folder and an output image path.

## Light and surface response

The fixed evening light takes its direction and colour cues from the
fifth WEATHERCONFIG section of the PC MC 1.66 A Weather.ini. LocalSun
points opposite to SUNDIR. The renderer uses the RGB components of
SUNAMBIENTCOLOR, SUNDIFFUSECOLOR and SUNSPECULARCOLOR. The time of day,
extra skylight and exposure are rendering choices. There is no clock
driving this light and no claim of matching an original shader.

The enamel shader estimates an eye ray from the projection and uses a
face normal for the highlight. CARREFLECTIONLUM scales the brightness
of an analytic horizon by 1.13750. CARREFLECTIONFACTOR sets the weight
of local lighting to 0.65. This effect does not reflect nearby objects.
The ocean uses a repeating pattern on a horizontal plane.

## Mist and the horizon

The daylight shader starts blending surfaces towards the horizon tint
beyond 75 metres. It uses the depth supplied in `position.w` for mist,
the water fade and the range of ground shadows. The sky approaches the
same tint at low angles. The sea fades with depth and with the angle
of the view ray, smoothing the join even close to the water.

The synthetic check compares the centre of white panels at 50, 150 and
400 metres with the expected colour, allowing one level per channel.
A separate view checks three rows at the centre of the horizon. Neither
check establishes how a real coastline looks in motion.

## What casts a shadow

- GroundShade projects triangles from buildings and placed objects onto
  sampled terrain. Each sector has a 768 by 768 map at one metre per
  texel. Overlaps keep the strongest opacity. Placed objects cast a
  lighter shadow. The close detail variant is skipped to avoid counting
  both versions of one object.
- Terrain and road surfaces read the map with bilinear filtering. The
  effect fades between 115 and 210 metres of view depth. Texture limits
  can prevent a map from being created. The rasterizer budgets eight
  million bounding box pixels per page. The loader reports both limits.
- The cast_vehicle helper builds two soft patches on a tangent plane.
  One follows the footprint and the other approximates the roof offset.
  The driving sample does not call this helper. The synthetic scene
  draws a shadow patch directly.

Vertical walls and stacked bridges are outside this approximation.
A triangle needs a ground sample at all three vertices. Shadows do not
continue across sector boundaries. Leaf cutouts are missing from the
projection. Some branches still lack foliage. These are visual
effects. They have no effect on contacts or the simulation step.

## What the checks cover

The synthetic scenery check projects a triangle three metres above
flat ground. It checks a dark sample near the expected offset and a
clear one behind it. It also compares the final images at simulated
rates of 30, 144 and 1,000 frames per second after 90 physics steps.
The vertex layout now takes 48 bytes instead of 36.

Earlier runs of the sampler cache check with the software option also
opened a hardware device. In d3d12_sampler_cache_warp both requests now
select WARP. Two requests on the same adapter can return the same
device, so that path expects seven factory refusals. The mixed check,
d3d12_sampler_cache_hardware, requires distinct devices and includes the
eighth refusal for a resource from another device.

These are checks defined by the sources. The change does not establish
a performance gain, hardware results or a complete drive in the game.

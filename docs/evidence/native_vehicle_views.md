# Onboard views, drivetrain and tires

The reference executable for the PC MC 1.66 A analysis had SHA-256
`3e371d4918ff2b05ce9cb291162fcefee6378305227cefff2d367c4e132a9a30`.
The work used locally supplied assets without running that executable.

## Established findings

The PC call chain 0x008E8880, 0x008E3550 opens `Cameras.bin`.
0x008D2B60 uses the angle at +4 and the ratio at +8. The file under
`Euro/Bnk/DataBase` is 362,380 bytes long. Its header gives six IDs,
followed by 144 groups starting at offset 40. The first group, 9997,
reserves 12 entries without records in the file. The remaining groups
total 567 entries with as many zero words followed by 632-byte records.
All 567 records repeat version 100013 at +184 and the correct group ID
at +188. The camera reader selects types 23, 24, 43 and 44 at +192 (140, 138,
138 and 135 records respectively). The existing system handles other views.

Interpreting the triples at +404 and +420 as local position and target
agrees with the poses and images inspected. In group 236, type 23 looks
from (0.32845, 0.86372, -0.12910) toward (0.32905, 0.77820, 1.37778)
at an angle of 65 degrees. Type 24 sits closer to the center and farther
forward, with an angle of 60 degrees. Types 43 and 44 look toward
decreasing Z. Groups 118 and 266 are distinct.

## Drivetrain and tires

The client retains its driving model. The car physics and tuning notes
describe catalog data and reading conventions. The interpreted split
applies only to the two all-wheel-drive tokens and a `Transmission_Primacy`
value from 1 through 99. For the TT, 40 sends 40% to the front and 60%
to the rear. Strict mode keeps the inspection split. A rear-wheel-drive
car with a nonzero value still drives the rear wheels. No additional
cap has been demonstrated.

The TT's `Default_Rims` record gives 265/40 R18 and 235/40 R18.
The vehicle model accepts a separate unloaded radius per axle (0.3346 and
0.3226 m for these tires) for contacts, rotational speeds and conversion of
torque to ground force. The driving sample still uses one radius.
Engine speed retains a single reference radius. The radius override still applies uniformly.
These dimensions cannot yet reliably select one of the six profiles in
`tires.bnk`. Three identical profiles and the path string alone at
0x00F27918 establish neither a mass threshold nor a grip model.

## Camera lookup

The integer `Camera` column of `TDU_CarPhysicsData` determines the group
independently of `ID_Car` and `Same_IK`. Of 210 local catalog mappings,
27 differ from `ID_Car`. `TT_Cpe_QS` maps to 236, `Must_GT` to 118 and
`Must_Vol` to 266. Saleen models 284 through 286 use 118 and models
287 through 289 use 266. A missing `Camera` has no car ID fallback.

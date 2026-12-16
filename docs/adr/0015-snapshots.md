# 15. Snapshots set bus values in priority order, with fades on the game thread

Status: accepted (2026-12-16)

## Context

A pause menu makes the game sounds quiet and dull, and a dive puts all sound
under water. A sound designer wants each such state as data with a name, a
fade time and an order, and the game only turns it on and off (spec, user
stories 25, 26 and 54). Two of them can be on at the same time, and the
result must not depend on which one came first.

The keys of the mix file and the meaning of a value are hard to change,
because each game sets its mix with them. The audio thread must never
allocate or wait (ADR 0005), and the fades follow the game time, as the
ducking does (ADR 0014).

## Decision

1. A snapshot is a table `[snapshot.NAME]` with `fade_ms` (0 to 60000,
   default 500) and `priority` (a whole number from 0 to 255, default 128,
   as the priority of an event). A mix has at most 64 snapshots. A table
   `[snapshot.NAME.bus.BUS]` gives the values for one bus, with the names
   and the limits of the keys of the bus: `volume_db`, `low_pass_hz`,
   `high_pass_hz`, and `decay_seconds` and `damping` in a table `reverb`.
   The master bus can have all of them but the reverb.
2. A snapshot sets a value. It does not add to the value of the mix file, so
   a designer reads the result in one place. A value that a snapshot does
   not name stays.
3. `room_size` and `pre_delay_ms` are the lengths of the delay lines. A
   change while a tail plays bends its pitch or clicks, so a snapshot cannot
   change them, and the keys are an error with a hint: a game that changes
   its room fades between two buses with a reverb. `parent`, the sends and
   the limiter are an error too.
4. Each snapshot has an amount from 0 to 1, which moves in a straight line to
   1 over `fade_ms` while the snapshot is on, and back to 0 over the same
   time. A snapshot that turns around goes on from its amount.
   `rkau_context_update` moves the amounts by its game time, 100 ms at most,
   for the reason of ADR 0014, point 9.
5. For each value, the blend starts at the value of the mix file. Each
   snapshot with an amount above 0 then moves it towards its own value by the
   amount, the lowest priority first, and in file order for the same one. So
   the snapshot with the highest priority has the last word, and while it
   fades, the result of the others shows through.
6. A volume blends as a linear gain, like the fades of events: in dB, a fade
   to a very low volume would be silent for most of its time. A cutoff
   blends in octaves, the way the ear hears frequency. A reverb value blends
   in a straight line.
7. A filter that the bus does not have in the mix file starts fully open: a
   low-pass filter at 0.45 times the sample rate, a high-pass filter at 10
   Hz. Such a filter still changes the sound a little, so the bus also moves
   from its sound with no filter to the one with it over 5 ms, and back when
   the last snapshot ended. The filter is then off and costs nothing.
8. The bus filters are state-variable filters, as the ones of the voices (ADR
   0012, point 7), because their cutoffs move now. The response is the one
   of ADR 0010. A cutoff moves by at most one octave in each 5 ms.
9. The reverb keeps its delay lines, and moves the gains and the filters of
   its lines and its input gain in a straight line for each frame. Each
   step between two settings that are stable is stable too.
10. Each changed value goes to the audio thread as a command, with a ramp
    over the time that its snapshots moved, at least 5 ms. The commands share
    the place of the ducking commands in the queue, with the same rule when
    the queue is full (ADR 0014, point 9). An update in which no fade moves
    sends nothing. After the last fade, the value is exactly the one of the
    mix file.

## Consequences

- Ducking keeps a volume of its own, so it lowers the volume of a snapshot
  too.
- A game that updates with its time at 0 while it is paused holds the fade of
  its pause snapshot. It gives the real time and pauses its sounds with
  `rkau_bus_set_paused`, or uses a fade of 0 ms.
- With a fade shorter than 5 ms for each octave of a cutoff move, the cutoff
  arrives later than the volume.
- A fade is a straight line between two updates. With 100 ms between two
  updates, a cutoff and two snapshots that fade at the same time follow
  their exact lines only at the updates.
- The tail that plays at a change of the decay time or the damping keeps its
  level, and then falls with the new settings. Sound that has not reached the
  delay lines yet gets the new settings.
- The sends and the limiter cannot change in a snapshot. A later change can
  add them with no change of the file format.
- Hot reload of the mix keeps the active snapshots by name; that is a later
  change.

# Mix files

A mix file tells how the sounds of the events come together: a tree of
buses with volumes, filters, reverbs and effects, rules that make one bus
quieter while another one plays (ducking), and snapshots that change the
mix for a time, for example in a pause menu. The game loads it with
`rkau_mix_load`. A context has one mix file. Without a mix, all sounds play
on the master bus, with no effects.

A mix file is a TOML 1.1 file with no dates
([adr/0007-event-and-mix-data-in-toml.md](adr/0007-event-and-mix-data-in-toml.md)).
The examples on this page are parts of
[tests/docs/data/mix.toml](../tests/docs/data/mix.toml), which the tests
load with no warning.

## Buses

Each bus is a table in the table `bus`: `[bus.NAME]`. An event plays on the
bus of its `bus` key. Each bus mixes the sounds of its events and of its
child buses, and gives the result to its parent bus. The master bus, `master`,
always exists and gives the output of the context.

<!-- example: tests/docs/data/mix.toml#buses -->
```toml
[bus.master]
volume_db = -1

[bus.master.limiter]
ceiling_db = -1
release_ms = 100

# The sounds of the game world. A pause menu pauses this bus.
[bus.game]

[bus.sfx]
parent = "game"
volume_db = -3

[bus.dialog]
parent = "game"

[bus.music]
volume_db = -9

[bus.ui]
high_pass_hz = 150
```

| Key | Value | Default |
| --- | --- | --- |
| `parent` | The name of the parent bus. The master bus has no parent. | `master` |
| `volume_db` | From -96 to 24. | 0 |
| `low_pass_hz` | The cutoff of a low-pass filter, from 10 Hz to 0.45 times the sample rate. | No filter. |
| `high_pass_hz` | The cutoff of a high-pass filter, with the same limits. | No filter. |
| `limiter` | A table, only on the master bus. | No limiter. |
| `reverb` | A table, not on the master bus. | No reverb. |
| `sends` | A table, not on the master bus. | No sends. |
| `effects` | A list of tables, at most 8. | No effects. |

The filters are 2-pole Butterworth filters (12 dB per octave). A change of
a volume, a pause and a resume of a bus move over 5 ms, so that they do not
click
([adr/0010-bus-graph-filters-and-limiter.md](adr/0010-bus-graph-filters-and-limiter.md)).
A mix has at most 256 buses, the master bus included, and at most 16 levels.

The game finds a bus with `rkau_bus_find`, and pauses a bus and all buses
below it with `rkau_bus_set_paused`, for example the bus `game` in a pause
menu. `rkau_bus_set_volume` gives a bus the volume that the player chose. It
multiplies the volume here, so the mix keeps its balance and a change of this
file keeps the choice of the player. `rkau_bus_stop_all` stops all sounds of
a bus.

### `limiter`

The table `[bus.master.limiter]` keeps each sample of the output at or under
a ceiling, with the same gain for all channels:

- `ceiling_db`: from -60 to 0. The default is -1.
- `release_ms`: the time in which the gain comes back, from 1 to 10000. The
  default is 100.

The limiter looks 1.5 ms ahead, so it delays the output by 1.5 ms.

## Reverb and sends

<!-- example: tests/docs/data/mix.toml#reverb -->
```toml
[bus.sfx.sends]
hall = -10

[bus.hall]
parent = "game"

[bus.hall.reverb]
decay_seconds = 2.5
room_size = 0.8
damping = 0.4
pre_delay_ms = 20
```

A bus with a `reverb` table plays only the echoes of its sound, on all
channels except the center and the low frequency channel
([adr/0014-reverb-sends-and-ducking.md](adr/0014-reverb-sends-and-ducking.md)).
Other buses send their sound to it with `sends`: the bus `sfx` here plays
its sound, and also sends it 10 dB quieter to the hall.

| Key of `reverb` | Value | Default |
| --- | --- | --- |
| `decay_seconds` | The time in which the low frequencies of the echoes fall by 60 dB, from 0.1 to 20. | 1.5 |
| `room_size` | The time between the echoes, from 0 (a small room) to 1 (a large hall). | 0.5 |
| `damping` | How much faster the high frequencies fall, from 0 (not faster) to 1. | 0.5 |
| `pre_delay_ms` | The time before the first echo, from 0 to 200. | 10 |

Each key of a `sends` table is the name of another bus, and its value is
the level of the send in dB, from -96 to 24. A send takes the sound after
the filters, the reverb, the effects and the volume of the bus. A loop of
parents and sends is an error. Each reverb needs about 215 KiB of memory at
48 kHz.

## Effects

A list of tables `[[bus.NAME.effects]]` puts effect plug-ins on a bus. The
key `type` is the name of the plug-in that the game registered, and the
other keys are the settings of the plug-in. The effects of a bus play in
file order, after its filters and reverb and before its volume and sends.
[Plug-ins](plugins.md) has an example.

## Ducking

<!-- example: tests/docs/data/mix.toml#ducking -->
```toml
[[ducking]]
when = "dialog"
target = "music"
amount_db = 9
attack_ms = 80
release_ms = 600
```

Each table `[[ducking]]`, in the list `ducking`, is a rule that makes a bus
quieter while another bus plays, at most 64 rules. Here the music gets 9 dB quieter while a line
of dialog plays.

| Key | Value | Default |
| --- | --- | --- |
| `when` | The name of the bus that starts the rule. | Required. |
| `target` | The name of the bus that gets quieter. | Required. |
| `amount_db` | How much quieter, from 0 to 96. | Required. |
| `attack_ms` | The time to the full amount, from 0 to 10000. | 100 |
| `release_ms` | The time back, from 0 to 10000. | 500 |

The bus `when` plays while an instance plays on it or on a bus below it.
Instances that are paused, virtual, or fade out after a stop do not count,
and neither do the ones on a bus with the player volume 0.
The bus `target` is not `when`, and neither bus is below the other. Of
the rules with the same target, the one that makes it the quietest counts.
The times are game time: they move with the time of `rkau_context_update`,
100 ms at most in one update.

## Snapshots

<!-- example: tests/docs/data/mix.toml#snapshots -->
```toml
[snapshot.pause]
fade_ms = 300
priority = 200

[snapshot.pause.bus.music]
volume_db = -21
low_pass_hz = 800

[snapshot.underwater]
fade_ms = 1000

[snapshot.underwater.bus.game]
low_pass_hz = 500

[snapshot.underwater.bus.hall.reverb]
decay_seconds = 4
damping = 0.8
```

A snapshot sets values of buses while the game has it active. Each one is a
table in the table `snapshot`, `[snapshot.NAME]`, at most 64 of them
([adr/0015-snapshots.md](adr/0015-snapshots.md)):

| Key | Value | Default |
| --- | --- | --- |
| `fade_ms` | The time from no effect to the full one, and back, from 0 to 60000. | 500 |
| `priority` | A whole number from 0 to 255. | 128 |

A table `[snapshot.NAME.bus.BUS]` gives the values that the snapshot sets on
one bus: `volume_db`, `low_pass_hz` and `high_pass_hz`, and in a table
`reverb` the `decay_seconds` and `damping` of a bus with a reverb. Each value
has the limits of the key of the bus. It takes the place of the value of the
bus, and does not add to it. The other keys of a bus cannot change in a
snapshot: to change the room of a reverb, fade between two buses that each
have a reverb.

The game finds a snapshot with `rkau_snapshot_find`, and turns it on and off
with `rkau_snapshot_set_active`. Active snapshots apply in the order of their
`priority`, the highest last, and in file order for the same priority. A
volume fades as a linear gain, a cutoff in octaves. A filter that the bus
does not have starts fully open. The ducking rules also lower a volume that
a snapshot sets.

The snapshot fades are game time, as the ducking times are. When a game
gives the time 0 to `rkau_context_update` while it is paused, the fade of
its pause snapshot stops too. So give the real time in a pause, and pause
the game sounds with `rkau_bus_set_paused`.

## Errors and warnings

An unknown bus, a loop of parents or sends, a limiter on another bus, a
reverb on the master bus, a snapshot value that a snapshot cannot change, an
effect type that no plug-in has, and a known key with a wrong type or value
are errors: the load fails with `RKAU_ERROR_INVALID_FILE` and changes
nothing. An unknown key is a warning. The diagnostics callback gets each one
with its file, line and column. An event whose bus is not in the mix plays
on the master bus, with a warning.

## Changes while the game runs

After `rkau_file_changed` for the mix file, all of the new mix applies at
once. Values ramp over 5 ms or more, and the pauses, the active snapshots
and the ducking go on. When the way of the sound through the buses changes,
the output fades out and in again over 5 ms each, so that it does not click.
See [adr/0017-hot-reload.md](adr/0017-hot-reload.md).

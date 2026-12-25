# Ambient sound beds

`OloEngine/src/OloEngine/Audio/Ambience/` plays the background of a world: a few looping layers
around the listener whose levels follow the world's state (#1756). A crowd of twenty thousand is one
layer, not twenty thousand sources.

| piece | what it does |
|---|---|
| `AmbientField` | Sums many small sources into one level and one direction. |
| `WeatherAmbience` | Turns the scene's wind and precipitation settings into four levels. |
| `AmbientBeds` | Plays the layers, one voice each, and moves them smoothly. |

A game reads its own state, fills one `AmbientField` per layer, and hands the results to
`AmbientBeds` once per displayed frame. KESTREL's
[resort sound](../../OloEditor/KestrelProject/docs/experience/resort-sound.md) is the example.

## Levels from counts

Unrelated sounds add in power. An emitter of strength `n` at distance `d` contributes
`n × (ReferenceMetres / max(d, ReferenceMetres))²`, less `AbsorptionDbPerKm`. The bed's level is the
root of the sum, so it falls 6 dB per doubling of distance, rises 6 dB for four times the people, and
levels off at 1 when `FullStrength` is reached. Strength is a count: give a queue of 200 as one emitter
of 200.

The direction is the power-weighted mean. One lift is a point, a crowd on all sides has no direction,
and an emitter closer than `ReferenceMetres` loses its side, so flying over it does not flip the sound.

## A bed file

```yaml
Beds:
  - {Name: Wind, Clip: Audio/Beds/Wind.wav, GainDb: -4, AttackSeconds: 0.8, ReleaseSeconds: 1.2, Priority: 0.45}
```

`Name` and `Clip` are required. The clip is a seamless mono loop, relative to the asset directory.
`GainDb` is 0 or less. The file is refused whole, with the reason, when any value is wrong; a clip that
does not load is an error in the log and silences only its own bed.

## Rules

- **Beds never react to each other.** There is no ducking and no compressor, so nothing can pump. Fix a
  mix that is too loud in the gains.
- **Leave voices for single sounds.** A bed takes a voice only while it is heard, and its priority
  stays below 0.5, the default of every other sound. Play a response to an event as an ordinary
  `AudioSource` or audio event at its world position, beside the beds.
- **Place a bed with `AudioSource::SetListenerRelative`, not with a pan.** miniaudio's pan does nothing
  on a device with more than two channels. The call keeps the summed power of all speakers constant
  while the direction changes, on every speaker layout.
- **Call `SetConfig` before `SetListenerRelative`, and leave a bed's minimum gain alone.** `SetConfig`
  writes the attenuation model and would switch the placement off. The minimum gain holds what keeps
  the power constant, and it is why a listener's cone does not mute a bed.

## The listener

The active `AudioListenerComponent` is the listener. A scene without one is heard from its primary
camera. Beds do not use it: they are placed relative to the head by the `AmbientListener` the game
passes to `AmbientField`.

## Measuring without a device

`AudioEngine::Init({ .Offline = true, .Channels = 2, .SampleRate = 48000 })` opens no device and
plays nothing. `AudioEngine::RenderOffline` pulls the next frames of the mix. The whole engine runs as
usual, reverb and voice budget included, on any channel count. `OloEngine/tests/Audio/OfflineAudio.h`
wraps it for tests.

`OLO_AUDIO_SILENT=1` is the switch for a whole running app: it plays in real time to a silent device.
The `run-oloengine` driver and the packaged-game checks set it.

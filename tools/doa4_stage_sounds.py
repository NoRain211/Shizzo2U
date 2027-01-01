# SPDX-License-Identifier: GPL-3.0-or-later
"""A DOA4 stage's own sounds for its converted folder: WAV files and sounds.json.

convert_doa4_stage.py calls stage_sounds() with the disc it reads. The cues, volumes, places and
distances below are DOA4's own (its sound objects hold them); the sounds come from your disc.
"""
import array
import math
import struct
import subprocess
from collections import namedtuple

from import_doa4_voices import open_archive, read_afs_entries
from import_soundtrack import resolve_ffmpeg, run_tool
from xact import be_at, wave_bank, xma1_riff

RATE = 48000
LOOP_FADE = RATE * 30 // 1000  # a loop's end blends into its start: XMA loops on frames, a WAV on samples

# (sound bank, its cue, DOA4's volume). The sounds of one event play together, so they become one file.
# Full volume up to near metres from the camera, then less and less until far, where far_volume of it is left.
# loop: it plays for as long as the game asks for it.
Event = namedtuple("Event", "layers near far far_volume loop", defaults=(0.0, False))
# every: seconds between two plays, at random; None loops. pos None: everywhere alike, as DOA4 has them on the stage.
Ambience = namedtuple("Ambience", "name layer pos near far far_volume every", defaults=(None, 0.0, 0.0, 0.0, None))

SYSTEM, MARKET, DOJO, CASINO, CLUB = 2, 62, 64, 68, 82  # the banks' entries in snd.afs; each one's waves are the entry before it


def _market(cue, volume):
    return MARKET, "mk_" + cue, volume


def _car(cue, volume):
    return CASINO, "cp_" + cue, volume


def _step(cue):
    # Fighters' steps play at 0.28 where a stage's sounds play at 0.4.
    return Event(((SYSTEM, cue, 0.28 / 0.4),), 5.0, 40.0, 0.75)


EVENTS = {
    # Sounds 464 and 465 (0x8268be18): a fighter slammed into the wall, and on the floor's danger zone.
    "RAY": {name: Event(((CLUB, "ray_wall_hit_stereo", 0.8),), 20.0, 50.0, 0.5) for name in ("wall_burst", "floor_burst")},
    # Sound 140 (0x82e68210): the script of both its tracks, 0x2d and 0x2e, which 0x8265c478 starts.
    "NY": {"revolving_wall": Event(((DOJO, "ny_donden_hit", 0.94),), 26.0, 133.01)},
    # Ids 0xbf..0xc5 and 0x118, played by the cars (0x825a6f48, 0x825a60f0) and on a hit (0x825a9620).
    "CP": {
        "car_engine": Event((_car("car_run", 1.0),), 5.63, 31.0, 0.1, True),
        "car_siren": Event((_car("police_siren", 0.94),), 6.0, 65.0, 0.036 / 0.94, True),
        "car_passing": Event((_car("car_passed", 0.5),), 5.0, 40.0),
        "car_tires": Event((_car("car_change_lane", 0.56),), 17.0, 82.0),
        "car_horn": Event((_car("car_klaxon", 1.0),), 12.0, 36.0),
        "car_hit": Event((_car("car_hit", 0.8), _car("car_hit_lfe", 0.2)), 20.0, 90.0),
        "car_graze": Event((_car("car_graze", 0.8),), 20.0, 90.0),
    },
    "MK": {
        "stall_apple": Event((_market("woodbox_break", 0.8), _market("fall_apple", 0.6)), 20.0, 200.0),
        "stall_cheese": Event((_market("woodbox_break", 0.8), _market("fall_cheese", 0.6)), 20.0, 200.0),
        "stall_fish": Event((_market("woodbox_break", 0.8), _market("fall_fishcase", 0.3)), 20.0, 200.0),
        "stall_wood": Event((_market("woodbox_break", 0.8),), 20.0, 200.0),
        "cart": Event((_market("wagon_hit", 0.7),), 20.0, 200.0),
        "barrel": Event((_market("barrel_fall", 0.6),), 20.0, 200.0),
        "bottle": Event((_market("bottle_break", 0.6),), 20.0, 200.0),
        "heavy_fall": Event((_market("obj_fall_big1", 0.6),), 2.0, 200.0),
        "basket": Event((_market("basket_hit", 1.0),), 20.0, 200.0),
        "chicken": Event((_market("ck_scream01", 0.6),), 2.0, 15.0, 0.1 / 0.6),
        "balloons": Event((_market("balloontable_hit", 1.0),), 20.0, 200.0),
        "fence": Event((_market("ironfence_hit", 0.6),), 20.0, 200.0),
        "cafe": Event((_market("cafetable_hit", 1.0),), 20.0, 200.0),
        "door": Event((_market("door_hit", 0.9),), 10.0, 200.0),
    },
    "MK2": {
        "cart": Event((_market("wagon_hit", 0.7),), 16.0, 200.0),
        "balloon_stand": Event((_market("ironfence_hit", 0.6),), 5.0, 200.0),
        "balloon_pop": Event((_market("balloon_break", 0.8),), 40.0, 200.0),
        "coconut": Event((_market("coconut_hit", 0.8),), 16.0, 200.0),
        "coconut_land": Event((_market("coconut_fall", 0.8),), 16.0, 200.0),
        "water_step": _step("SE_FOOT_WA1"),
        "water_land_soft": _step("SE_LAND_WA1_S"),
        "water_land_hard": _step("SE_LAND_WA1_H"),
        "water_fall": _step("SE_DOWN_WA1"),
        "sand_step": _step("SE_FOOT_SND"),
        "sand_land_soft": _step("SE_LAND_SND_S"),
        "sand_land_hard": _step("SE_LAND_SND_H"),
    },
}

_AWNINGS = (((-14.268, -0.938, 0.381), 0.3, 200, 600), ((-7.062, -1.391, -3.602), 0.3, 300, 600),
            ((5.218, -2.111, -6.135), 0.3, 300, 600), ((11.672, -2.311, -7.831), 0.3, 200, 600),
            ((8.1, 0.089, -0.186), 0.2, 300, 700), ((13.805, -0.925, -0.26), 0.2, 300, 700),
            ((-6.905, 0.615, 3.142), 0.2, 300, 700), ((-11.301, 0.882, 5.889), 0.2, 300, 700))
AMBIENCE = {
    "CP": (
        Ambience("street", _car("ambience_stereo", 0.5434)),
        Ambience("casino", _car("casino_stereo", 0.3), (18.843, 2.143, 0.326), 4.04, 46.06, 0.0157 / 0.3),
    ),
    # Sounds 460 and 461 (objects 0x82e725d0, 0x82e72670). DOA4 plays the second from the rear speakers only.
    # Its volumes are 0.4 and 0.2. Here both are 7 dB lower, as loud as the quieter stages of DOA2U.
    "RAY": (
        Ambience("hum", (CLUB, "ray_ambience_stereo", 0.18)),
        Ambience("hum_back", (CLUB, "ray_ambience_back_stereo", 0.09)),
    ),
    "MK": (
        Ambience("sea", _market("sea_stereo", 0.4)),
        Ambience("gulls", _market("gull_stereo", 0.2)),
        *(Ambience("awning", _market("clothroof", volume), pos, 5.0, 20.0, 0.0, (low / 60.0, high / 60.0))
          for pos, volume, low, high in _AWNINGS),
    ),
    "MK2": (
        Ambience("sea", _market("sea_stereo", 0.4)),
        Ambience("gulls", _market("gull_stereo", 0.2)),
        Ambience("shore", _market("shore_stereo", 0.2), (12.318, -16.22, -49.505), 20.0, 400.0, 0.05 / 0.2),
        Ambience("awning", _market("clothroof", 0.3), (-36.085, -10.227, -30.792), 16.0, 200.0, 0.0,
                 (400 / 60.0, 800 / 60.0)),
    ),
}

# One wave of a cue: how loud (dB) and how high (cents) it plays, and how far the pitch varies either way.
Play = namedtuple("Play", "wave volume cents vary")


def volume_db(byte):
    """An XACT volume byte in dB: 0xb4 is 0, 0xff is +6."""
    return 39.69 * math.log10(max(byte, 1) / 180.0)


def _sound(data, at, cue):
    flags, _category, volume, cents = be_at(data, at, ">BHBh", cue)
    if flags & 1 == 0:
        return Play(be_at(data, at + 9, ">H", cue)[0], volume_db(volume), cents, 0)
    if be_at(data, at + 9, ">B", cue)[0] != 1:
        raise ValueError(f"{cue}: a sound with several tracks")
    track_volume, event = be_at(data, at + 10, ">Bi", cue)
    count, info = be_at(data, event, ">BI", cue)
    kind = info & 0x1F
    if count != 1 or kind not in (1, 4):
        raise ValueError(f"{cue}: a track that is not one wave")
    db, vary = volume_db(volume) + volume_db(track_volume), 0
    if kind == 4:
        low, high, quiet, loud, varies = be_at(data, event + 12, ">hhBBB", cue)
        if varies & 0x40:
            cents, vary = cents + (low + high) // 2, abs(high - low) // 2
        if varies & 0x80:
            db += (volume_db(quiet) + volume_db(loud)) / 2
    return Play(be_at(data, event + 8, ">H", cue)[0], db, cents, vary)


def cue_sounds(data):
    """Cue name -> the Plays it picks one of, of a big-endian XACT 2 sound bank."""
    if data[:4] != b"KBDS":
        raise ValueError("not a big-endian sound bank")
    simple, varied = be_at(data, 0x09, ">HH", "sound bank header")
    simple_at, varied_at = be_at(data, 0x1A, ">ii", "sound bank header")
    names = be_at(data, 0x3A, ">i", "sound bank header")[0]
    cues = {}
    for i in range(simple + varied):
        label = be_at(data, names + 6 * i, ">i", f"cue {i}'s name")[0]
        end = data.find(b"\0", label) if label >= 0 else -1
        if end < 0:
            raise ValueError(f"cue {i}'s name is outside the bank")
        name = data[label:end].decode("ascii")
        entry = simple_at + 5 * i if i < simple else varied_at + 15 * (i - simple)
        flags, at = be_at(data, entry, ">Bi", name)
        cues[name] = [at]
        if i >= simple and flags & 4 == 0:
            kind, count = be_at(data, at, ">HH", name)
            if kind >> 3 != 1:
                raise ValueError(f"{name}: unknown kind of variation {kind:#x}")
            cues[name] = [be_at(data, at + 8 + 6 * k, ">i", name)[0] for k in range(count)]
    return cues


class _Banks:
    """The wave and sound banks the events name, read once each."""
    def __init__(self, archive, ffmpeg):
        self.archive, self.ffmpeg, self.entries, self.banks = archive, ffmpeg, read_afs_entries(archive), {}

    def _entry(self, index):
        if index >= len(self.entries):
            raise ValueError("the sound archive has too few entries")
        self.archive.seek(self.entries[index][0])
        return self.archive.read(self.entries[index][1])

    def plays(self, bank, cue):
        if bank not in self.banks:
            waves, sounds = self._entry(bank - 1), self._entry(bank)
            self.banks[bank] = waves, wave_bank(waves), sounds, cue_sounds(sounds)
        _data, waves, sounds, cues = self.banks[bank]
        if not cues.get(cue):
            raise ValueError(f"this is not the expected DOA4 sound bank: no {cue}")
        plays = [_sound(sounds, at, cue) for at in cues[cue]]
        if any(play.wave >= len(waves) for play in plays):
            raise ValueError(f"{cue} plays a wave its bank does not have")
        return plays

    def pcm(self, bank, play):
        """(channels, samples) at 48 kHz, as high as the cue plays it."""
        data, waves = self.banks[bank][:2]
        offset, length, channels, rate, samples = waves[play.wave]
        speed = 2.0 ** (play.cents / 1200.0)
        # Through 32 kHz: two of the market's waves are as loud above 16 kHz as below, a mirror image from the
        # way they were made that nobody hears and that would only take up level.
        done = run_tool([self.ffmpeg, "-v", "error", "-i", "pipe:0", "-af",
                         f"asetrate={round(rate * speed)},aresample=32000,aresample={RATE}",
                         "-f", "s16le", "-c:a", "pcm_s16le", "pipe:1"],
                        input=xma1_riff(data[offset:offset + length], channels, rate), stdout=subprocess.PIPE, check=True)
        pcm = array.array("h")
        pcm.frombytes(done.stdout[:round(samples * RATE / (rate * speed)) * 2 * channels])  # XMA pads its last frame
        if not pcm:
            raise ValueError(f"wave {play.wave} of bank {bank} is empty")
        return channels, pcm


def mix(layers):
    """[(samples, gain)] -> (samples, volume): their sum, and what it must be played at to be as loud."""
    if len(layers) == 1:
        return layers[0]
    total = [0.0] * max(len(pcm) for pcm, _gain in layers)
    for pcm, gain in layers:
        for i, sample in enumerate(pcm):
            total[i] += sample * gain
    scale = min(1.0 / max(gain for _pcm, gain in layers), 32767.0 / max(1.0, max(map(abs, total))))
    return array.array("h", (int(sample * scale) for sample in total)), 1.0 / scale


def seamless(pcm, channels, fade=LOOP_FADE):
    """The samples as a loop without a click: the last ones fade into the first, which go."""
    fade = min(fade, len(pcm) // channels // 4) * channels
    if fade == 0:
        return pcm
    out = pcm[fade:]
    for i in range(fade):
        amount = (i // channels) / (fade // channels)
        at = len(out) - fade + i
        out[at] = int(out[at] * (1.0 - amount) + pcm[i] * amount)
    return out


def wav(pcm, channels):
    data = pcm.tobytes()
    return (b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVEfmt " +
            struct.pack("<IHHIIHH", 16, 1, channels, RATE, RATE * 2 * channels, 2 * channels, 16) +
            b"data" + struct.pack("<I", len(data)) + data)


def _files(banks, name, layers, files, loop=False):
    """Adds an event's files; its stage.json keys "files", "volume" and "pitch"."""
    choices = [banks.plays(bank, cue) for bank, cue, _volume in layers]
    if len(layers) > 1 and any(len(plays) != 1 or plays[0].vary for plays in choices):
        raise ValueError(f"{name}: only sounds without variations can play as one")
    made = []
    for play in choices[0]:
        parts = [(bank, play if i == 0 else choices[i][0], volume) for i, (bank, _cue, volume) in enumerate(layers)]
        decoded = [(banks.pcm(bank, part), volume * 10.0 ** (part.volume / 20.0)) for bank, part, volume in parts]
        channels = decoded[0][0][0]
        if any(other != channels for (other, _samples), _gain in decoded):
            raise ValueError(f"{name}: mono and stereo sounds cannot play as one")
        pcm, volume = mix([(samples, gain) for (_channels, samples), gain in decoded])
        made.append((channels, seamless(pcm, channels) if loop else pcm, volume))
    loudest = max(volume for _channels, _pcm, volume in made)
    names = []
    for i, (channels, pcm, volume) in enumerate(made):
        if volume < loudest:
            pcm = array.array("h", (int(sample * volume / loudest) for sample in pcm))
        names.append(f"sound_{name}{f'_{i + 1}' if len(made) > 1 else ''}.wav")
        files[names[-1]] = wav(pcm, channels)
    return {"files": names, "volume": round(loudest, 4),
            "pitch": round(max(play.vary for play in choices[0]) / 100.0, 2)}


def _distance(sound):
    return {"near": sound.near, "range": sound.far, "far_volume": round(sound.far_volume, 4)}


def stage_sounds(source, code, ffmpeg=None):
    """(file name -> WAV bytes, stage.json's "sounds") of a DOA4 stage; source: the ISO, disc folder or snd.afs.

    ({}, None) for a stage without sounds here, and, with a message, when they cannot be read.
    """
    code = code.upper()
    if code not in EVENTS:
        return {}, None
    files, events, ambience, made = {}, {}, [], {}
    try:
        with open_archive(source) as archive:
            banks = _Banks(archive, resolve_ffmpeg(ffmpeg))
            for name, event in EVENTS[code].items():
                events[name] = {**_files(banks, name, event.layers, files, event.loop), **_distance(event)}
            for item in AMBIENCE.get(code, ()):
                bank, cue, volume = item.layer
                if item.name not in made:  # the awnings share their files
                    made[item.name] = _files(banks, item.name, ((bank, cue, 1.0),), files, loop=item.every is None)
                sound = made[item.name]
                entry = {**sound, "volume": round(sound["volume"] * volume, 4)}
                if item.pos is not None:
                    entry.update(_distance(item), pos=list(item.pos))
                if item.every is not None:
                    entry["every"] = [round(seconds, 2) for seconds in item.every]
                ambience.append(entry)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"{code}: converted without its sounds: {error}. They need snd.afs from the DOA4 disc and an ffmpeg "
              "with the xma1 decoder (in tools/ffmpeg or on PATH).", flush=True)
        return {}, None
    return files, {"events": events, "ambience": ambience}

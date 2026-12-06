"""Exercise the shipped CLAP's port negotiation and speaker wiring without opening an editor."""
import argparse
import ctypes as c
from pathlib import Path


P, U, B, S, FP = c.c_void_p, c.c_uint32, c.c_bool, c.c_char_p, c.POINTER(c.c_float)
callback, ptr = c.CFUNCTYPE, c.POINTER


def with_callbacks(structure, *values):
    return structure(*(kind(value) if callable(value) else value
                       for (_, kind), value in zip(structure._fields_, values)))


class Version(c.Structure):
    _fields_ = [("major", U), ("minor", U), ("revision", U)]


class Entry(c.Structure):
    _fields_ = [("version", Version), ("init", callback(B, S)), ("deinit", callback(None)),
                ("factory", callback(P, S))]


class Host(c.Structure):
    _fields_ = [("version", Version), ("data", P), ("name", S), ("vendor", S), ("url", S),
                ("release", S), ("ext", callback(P, P, S)), ("restart", callback(None, P)),
                ("process", callback(None, P)), ("tick", callback(None, P))]


class Factory(c.Structure):
    _fields_ = [("count", callback(U, P)), ("descriptor", callback(P, P, U)),
                ("create", callback(P, P, P, S))]


class Plugin(c.Structure):
    _fields_ = [("descriptor", P), ("data", P), ("init", callback(B, P)), ("destroy", callback(None, P)),
                ("activate", callback(B, P, c.c_double, U, U)), ("deactivate", callback(None, P)),
                ("start", callback(B, P)), ("stop", callback(None, P)), ("reset", callback(None, P)),
                ("process", callback(c.c_int32, P, P)), ("ext", callback(P, P, S)), ("tick", callback(None, P))]


class PortInfo(c.Structure):
    _fields_ = [("id", U), ("name", c.c_char * 256), ("flags", U), ("channels", U), ("type", S), ("pair", U)]


class Ports(c.Structure):
    _fields_ = [("count", callback(U, P, B)), ("get", callback(B, P, U, B, ptr(PortInfo)))]


class Configuration(c.Structure):
    _fields_ = [("id", U), ("name", c.c_char * 256), ("inputs", U), ("outputs", U),
                ("has_input", B), ("input_channels", U), ("input_type", S),
                ("has_output", B), ("output_channels", U), ("output_type", S)]


class Configurations(c.Structure):
    _fields_ = [("count", callback(U, P)), ("get", callback(B, P, U, ptr(Configuration))),
                ("select", callback(B, P, U))]


class Surround(c.Structure):
    _fields_ = [("supports", callback(B, P, c.c_uint64)),
                ("mapping", callback(U, P, B, U, ptr(c.c_uint8), U))]


class Request(c.Structure):
    _fields_ = [("input", B), ("index", U), ("channels", U), ("type", S), ("details", P)]


class Requests(c.Structure):
    _fields_ = [("valid", callback(B, P, ptr(Request), U)), ("apply", callback(B, P, ptr(Request), U))]


class Latency(c.Structure):
    _fields_ = [("get", callback(U, P))]


class AudioBus(c.Structure):
    _fields_ = [("data32", ptr(FP)), ("data64", P), ("channels", U), ("latency", U), ("constant", c.c_uint64)]


class EventsIn(c.Structure):
    _fields_ = [("ctx", P), ("size", callback(U, P)), ("get", callback(P, P, U))]


class EventsOut(c.Structure):
    _fields_ = [("ctx", P), ("push", callback(B, P, P))]


class Parameter(c.Structure):
    _fields_ = [("id", U), ("flags", U), ("cookie", P), ("name", c.c_char * 256), ("path", c.c_char * 1024),
                ("minimum", c.c_double), ("maximum", c.c_double), ("default", c.c_double)]


class Parameters(c.Structure):
    _fields_ = [("count", callback(U, P)), ("info", callback(B, P, U, ptr(Parameter))),
                ("value", callback(B, P, U, ptr(c.c_double))), ("to_text", P), ("from_text", P),
                ("flush", callback(None, P, ptr(EventsIn), ptr(EventsOut)))]


class ParameterEvent(c.Structure):
    _fields_ = [("size", U), ("time", U), ("space", c.c_uint16), ("type", c.c_uint16), ("flags", U),
                ("id", U), ("cookie", P), ("note", c.c_int32), ("port", c.c_int16),
                ("channel", c.c_int16), ("key", c.c_int16), ("value", c.c_double)]


def set_key(params, handle, enabled):
    for index in range(params.count(handle)):
        info = Parameter()
        assert params.info(handle, index, c.byref(info))
        if info.name != b"External Trigger":
            continue
        event = ParameterEvent(c.sizeof(ParameterEvent), 0, 0, 5, 0, info.id, info.cookie,
                               -1, -1, -1, -1, enabled)
        incoming = with_callbacks(EventsIn, None, lambda _: 1, lambda *_: c.addressof(event))
        outgoing = with_callbacks(EventsOut, None, lambda *_: True)
        params.flush(handle, c.byref(incoming), c.byref(outgoing))
        current = c.c_double()
        assert params.value(handle, info.id, c.byref(current)) and current.value == enabled
        return
    raise AssertionError("External Trigger parameter missing")


class Process(c.Structure):
    _fields_ = [("time", c.c_int64), ("frames", U), ("transport", P), ("inputs", ptr(AudioBus)),
                ("outputs", ptr(AudioBus)), ("input_count", U), ("output_count", U),
                ("events_in", ptr(EventsIn)), ("events_out", ptr(EventsOut))]


# CLAP speaker IDs; the ordinal order inside a port is queried separately.
front = {0, 1, 2}
side, rear = {9, 10}, {4, 5}
height_front, height_back, height_side = {12, 14}, {15, 17}, {18, 19}
five = front | side | {3}
seven = five | rear
nine = seven | {6, 7}
layouts = {1: {2}, 2: {0, 1}, 3: front, 4: {0, 1} | rear, 50: five - {3}, 51: five,
           60: five - {3} | {8}, 61: five | {8}, 70: seven - {3}, 71: seven,
           512: five | height_side, 514: five | height_front | height_back,
           712: seven | height_side, 714: seven | height_front | height_back,
           716: seven | height_front | height_back | height_side,
           914: nine | height_front | height_back, 916: nine | height_front | height_back | height_side}
directions = ((True, 0), (True, 1), (False, 0))


def render_impulses(plugin, handle, mapping, rate, latency_ext, in_place, drain, test_key=False):
    block = 257
    channels = len(mapping)
    keyed_output = {speaker: bytearray() for speaker in mapping}
    assert plugin.activate(handle, rate, 1, block)
    try:
        latency = latency_ext.get(handle)
        assert latency < rate
        markers = [769 + channel * 11 for channel in range(channels)]
        arrays = [[(c.c_float * block)() for _ in range(channels)] for _ in range(3)]
        if in_place:
            arrays[2] = arrays[0]
        pointers = [(FP * channels)(*bus) for bus in arrays]
        buses = [AudioBus(table, None, channels, 0, 0) for table in pointers]
        inputs, outputs = (AudioBus * 2)(*buses[:2]), (AudioBus * 1)(buses[2])
        incoming = with_callbacks(EventsIn, None, lambda _: 0, lambda *_: None)
        outgoing = with_callbacks(EventsOut, None, lambda *_: True)
        data = Process(0, block, None, inputs, outputs, 2, 1, c.pointer(incoming), c.pointer(outgoing))
        assert plugin.start(handle)
        try:
            end = markers[-1] + latency + 513
            for first in range(0, end, block):
                data.time, data.frames = first, min(end - first, block)
                for channel, marker in enumerate(markers):
                    if test_key:
                        speaker = mapping[channel]
                        for frame in range(data.frames):
                            position = first + frame
                            arrays[0][channel][frame] = 0.125 if (position // (speaker + 7)) % 2 else -0.125
                            arrays[1][channel][frame] = (4.0 if position % 32 < 16 else -4.0) if speaker == 0 else 0.0
                    else:
                        c.memset(arrays[0][channel], 0, block * 4)
                        if first <= marker < first + data.frames:
                            arrays[0][channel][marker - first] = 0.125
                assert plugin.process(handle, c.byref(data)) != 0
                for channel, marker in enumerate(markers):
                    if test_key:
                        keyed_output[mapping[channel]].extend(c.string_at(arrays[2][channel], data.frames * 4))
                        continue
                    expected = (c.c_float * data.frames)()
                    if first <= marker + latency < first + data.frames:
                        expected[marker + latency - first] = 0.125
                    actual = arrays[2][channel][:data.frames]
                    error = max(abs(a - b) for a, b in zip(actual, expected))
                    assert error < 1.0e-6, (channels, rate, channel, first, latency, error)
                drain()
        finally:
            plugin.stop(handle)
    finally:
        plugin.deactivate(handle)
    return keyed_output if test_key else latency


def run(module_path, rates):
    library = c.CDLL(str(module_path))
    entry = Entry.in_dll(library, "clap_entry")
    assert entry.init(str(module_path).encode())
    pending = []
    host = with_callbacks(Host, Version(1, 2, 0), None, b"ADI surround test", b"ADI", b"", b"1",
                lambda *_: None, lambda _: None, lambda _: None, lambda _: pending.append(True))
    try:
        factory_handle = entry.factory(b"clap.plugin-factory")
        handle = Factory.from_address(factory_handle).create(factory_handle, c.byref(host), b"audio.adi.l")
        assert handle
        plugin = Plugin.from_address(handle)
        try:
            assert plugin.init(handle)
            def extension(name, interface):
                address = plugin.ext(handle, name.encode())
                assert address, name
                return interface.from_address(address)

            def drain():
                for _ in range(64):
                    if not pending:
                        return
                    pending.clear()
                    plugin.tick(handle)
                raise AssertionError("Unbounded CLAP main-thread callback")

            ports = extension("clap.audio-ports", Ports)
            configs = extension("clap.audio-ports-config", Configurations)
            surround = extension("clap.surround/4", Surround)
            requests = extension("clap.configurable-audio-ports/1", Requests)
            latency = extension("clap.latency", Latency)
            parameters = extension("clap.params", Parameters)
            info, config = PortInfo(), Configuration()
            for (direction, index), expected_id in zip(directions, (32768, 32769, 1)):
                assert ports.get(handle, index, direction, c.byref(info))
                assert (info.channels, info.type, info.id) == (2, b"stereo", expected_id)
            assert not ports.get(handle, 2, True, c.byref(info))
            assert not configs.select(handle, 0xFFFFFFFF)
            assert not surround.supports(handle, 1 << 63)
            assert configs.count(handle) == len(layouts)
            seen = set()
            for index in range(configs.count(handle)):
                assert configs.get(handle, index, c.byref(config)) and configs.select(handle, config.id)
                expected = layouts[config.id]
                count = len(expected)
                assert config.id not in seen
                seen.add(config.id)
                assert (config.inputs, config.outputs, config.input_channels, config.output_channels) == (2, 1, count, count)
                assert surround.supports(handle, sum(1 << speaker for speaker in expected))
                wire = (c.c_uint8 * count)()
                for direction, port in directions:
                    assert ports.get(handle, port, direction, c.byref(info)) and info.channels == count
                    assert surround.mapping(handle, direction, port, wire, count - 1) == 0
                    assert surround.mapping(handle, direction, port, wire, count) == count
                    assert set(wire) == expected, (config.name, list(wire), expected)
                batch = (Request * 3)(*(Request(d, port, count, info.type, c.cast(wire, P)) for d, port in directions))
                assert requests.valid(handle, batch, 3) and requests.apply(handle, batch, 3)
                batch[1].index = 0
                assert not requests.valid(handle, batch, 3) and not requests.apply(handle, batch, 3)
                assert ports.get(handle, 0, True, c.byref(info)) and info.channels == count
                for rate in rates:
                    for in_place in (False, True):
                        render_impulses(plugin, handle, list(wire), rate, latency, in_place, drain)
                if config.id in (51, 714, 916):
                    set_key(parameters, handle, 1)
                    canonical = render_impulses(plugin, handle, list(wire), 48000, latency, False, drain, True)
                    # The hot front-left key must reduce the programme there, with LFE excluded.
                    front_data = (c.c_float * (len(canonical[0]) // 4)).from_buffer(canonical[0])
                    lfe_data = (c.c_float * len(front_data)).from_buffer(canonical[3])
                    assert abs(front_data[-64]) < 0.09 and abs(lfe_data[-64]) > 0.12
                    reversed_map = (c.c_uint8 * count)(*reversed(wire))
                    reversed_batch = (Request * 3)(*(Request(d, port, count, info.type, c.cast(reversed_map, P))
                                                       for d, port in directions))
                    assert not requests.valid(handle, reversed_batch, 1)
                    assert not requests.apply(handle, reversed_batch, 1)
                    invalid_map = (c.c_uint8 * count)(*([0] * count))
                    invalid_batch = (Request * 3)(*(Request(d, port, count, info.type, c.cast(invalid_map, P))
                                                    for d, port in directions))
                    assert not requests.valid(handle, invalid_batch, 3)
                    assert not requests.apply(handle, invalid_batch, 3)
                    assert surround.mapping(handle, True, 0, wire, count) == count
                    assert list(wire) == list(reversed(reversed_map))
                    assert requests.valid(handle, reversed_batch, 3) and requests.apply(handle, reversed_batch, 3)
                    for direction, port in directions:
                        assert surround.mapping(handle, direction, port, wire, count) == count
                        assert list(wire) == list(reversed_map)
                    custom = render_impulses(plugin, handle, list(wire), 48000, latency, True, drain, True)
                    assert custom == canonical, (config.name, "speaker order changed the programme or key")
                    set_key(parameters, handle, 0)
                print(config.name.decode(), count, "channels passed", flush=True)
            assert seen == layouts.keys()
        finally:
            plugin.destroy(handle)
    finally:
        entry.deinit()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("module", type=Path)
    parser.add_argument("--rates", type=int, nargs="+", default=[48000])
    args = parser.parse_args()
    run(args.module.resolve(), args.rates)

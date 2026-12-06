// Test host for deterministic, non-interactive CLAP renders and state recall.
#include <clap/clap.h>
#include <algorithm>
#include <cmath>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#if defined(ADI_CLAP_WINDOWS_AUDIT)
#include "../validation/clap_windows_audit.hpp"
#endif
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;
using Bytes = std::vector<char>;

static void require(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

static Bytes read(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    require(file.is_open(), "Cannot open input");
    return {std::istreambuf_iterator<char>(file), {}};
}

static void write(const fs::path& path, const Bytes& data)
{
    std::ofstream file(path, std::ios::binary);
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    require(file.good(), "Cannot write output");
}

struct Library
{
#ifdef _WIN32
    HMODULE handle{};
#else
    void* handle{};
#endif
    const clap_plugin_entry_t* entry{};
    bool initialized{};

    explicit Library(const fs::path& path)
    {
#ifdef _WIN32
        handle = LoadLibraryW(path.c_str());
        if (handle) entry = reinterpret_cast<const clap_plugin_entry_t*>(GetProcAddress(handle, "clap_entry"));
#else
        auto executable = path;
#if defined(__APPLE__)
        if (fs::is_directory(path)) executable = path / "Contents" / "MacOS" / path.stem();
#endif
        handle = dlopen(executable.c_str(), RTLD_LOCAL | RTLD_NOW);
        if (handle) entry = static_cast<const clap_plugin_entry_t*>(dlsym(handle, "clap_entry"));
#endif
        require(entry && clap_version_is_compatible(entry->clap_version), "Invalid CLAP module");
        initialized = entry->init(path.string().c_str());
        require(initialized, "Cannot initialise CLAP module");
    }

    ~Library()
    {
        if (initialized) entry->deinit();
#ifdef _WIN32
        if (handle) FreeLibrary(handle);
#else
        if (handle) dlclose(handle);
#endif
    }
};

struct Host
{
    std::atomic<bool> callback{};
    clap_host_t api{CLAP_VERSION, this, "ADI parity", "ADI", "", "1",
                    [](const clap_host_t*, const char*) -> const void* { return nullptr; },
                    [](const clap_host_t*) {}, [](const clap_host_t*) {},
                    [](const clap_host_t* h) { static_cast<Host*>(h->host_data)->callback = true; }};

    void drain(const clap_plugin_t* plugin)
    {
        for (int pass = 0; callback.exchange(false); ++pass)
        {
            require(pass < 100, "Unbounded main-thread callback");
            plugin->on_main_thread(plugin);
        }
    }
};

struct SourceStream
{
    const Bytes& bytes;
    std::size_t position{};
    clap_istream_t api{this, [](const clap_istream_t* stream, void* dest, uint64_t count) -> int64_t {
        auto& self = *static_cast<SourceStream*>(stream->ctx);
        const auto n = std::min<uint64_t>(count, self.bytes.size() - self.position);
        if (n) std::memcpy(dest, self.bytes.data() + self.position, static_cast<size_t>(n));
        self.position += static_cast<std::size_t>(n);
        return static_cast<int64_t>(n);
    }};
};

struct OutputStream
{
    Bytes bytes;
    clap_ostream_t api{this, [](const clap_ostream_t* stream, const void* src, uint64_t count) -> int64_t {
        auto& destination = static_cast<OutputStream*>(stream->ctx)->bytes;
        if (count > (16U << 20) - destination.size()) return -1;
        const auto* first = static_cast<const char*>(src);
        destination.insert(destination.end(), first, first + count);
        return static_cast<int64_t>(count);
    }};
};

struct Instance
{
    const clap_plugin_t* api{};
    bool active{}, processing{};
    ~Instance()
    {
        if (processing) api->stop_processing(api);
        if (active) api->deactivate(api);
        if (api) api->destroy(api);
    }
};

struct Ports
{
    std::vector<clap_audio_buffer_t> buffers;
    std::vector<std::vector<float*>> pointers;
    std::vector<std::vector<std::vector<float>>> samples;

    Ports(const clap_plugin_t* plug, const clap_plugin_audio_ports_t* ports, bool input, uint32_t block)
    {
        const auto count = ports->count(plug, input);
        require(count && count < 32, "Unexpected port count");
        samples.resize(count);
        pointers.resize(count);
        buffers.resize(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            clap_audio_port_info_t info{};
            require(ports->get(plug, i, input, &info) && info.channel_count && info.channel_count <= 64,
                    "Invalid audio port");
            if (!i) require((info.flags & CLAP_AUDIO_PORT_IS_MAIN) && info.channel_count == 2,
                            "Expected stereo main port");
            samples[i].resize(info.channel_count, std::vector<float>(block));
            for (auto& ch : samples[i]) pointers[i].push_back(ch.data());
            buffers[i].data32 = pointers[i].data();
            buffers[i].channel_count = info.channel_count;
        }
    }
};

struct Render
{
    Bytes pcm, state;
    uint32_t latency{};
};

enum class Recall { fresh, afterDefault, active, running };

static void restore(Instance& instance, Host& h, const Bytes& data)
{
    const auto* p = instance.api;
    const auto* st = static_cast<const clap_plugin_state_t*>(p->get_extension(p, CLAP_EXT_STATE));
    require(st, "Missing state extension");
    SourceStream source{data};
    require(st->load(p, &source.api) && source.position == data.size(), "State restore failed");
    h.drain(p);
}

static Bytes save(Instance& instance)
{
    const auto* p = instance.api;
    const auto* st = static_cast<const clap_plugin_state_t*>(p->get_extension(p, CLAP_EXT_STATE));
    require(st, "Missing state extension");
    OutputStream output;
    require(st->save(p, &output.api) && !output.bytes.empty(), "State save failed");
    return std::move(output.bytes);
}

static void processAudio(Instance& instance, Host& h, const clap_plugin_audio_ports_t* ports,
                         const Bytes& input, double rate, uint32_t block, Render& result,
                         const Bytes* activeState = nullptr, bool warmUpBeforeRecall = false)
{
    const auto* p = instance.api;
    if (const auto* mode = static_cast<const clap_plugin_render_t*>(p->get_extension(p, CLAP_EXT_RENDER)))
        require(mode->set(p, CLAP_RENDER_OFFLINE), "Offline mode refused");
    instance.active = p->activate(p, rate, 1, block);
    require(instance.active, "Activation failed");
    if (activeState && !warmUpBeforeRecall)
    {
        restore(instance, h, *activeState);
        result.state = save(instance);
    }
    const auto* lat = static_cast<const clap_plugin_latency_t*>(p->get_extension(p, CLAP_EXT_LATENCY));
    result.latency = lat ? lat->get(p) : 0;
    require(result.latency < 1000000, "Implausible reported latency");
    Ports src(p, ports, true, block), dst(p, ports, false, block);
    instance.processing = p->start_processing(p);
    require(instance.processing, "start_processing failed");
    const auto frames = input.size() / (2 * sizeof(float));
    require(frames && input.size() == frames * 2 * sizeof(float), "Expected interleaved stereo float32");
    result.pcm.resize(input.size());
    clap_input_events_t eventsIn{nullptr, [](const clap_input_events_t*) -> uint32_t { return 0; },
                                  [](const clap_input_events_t*, uint32_t) -> const clap_event_header_t* { return nullptr; }};
    clap_output_events_t eventsOut{nullptr, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};
#if defined(ADI_CLAP_WINDOWS_AUDIT)
    CallbackAudit audit(p, block);
#endif
    const std::size_t inputStart = warmUpBeforeRecall ? block : 0;
    const auto total = inputStart + frames + result.latency;
    for (std::size_t first = 0; first < total; first += block)
    {
        if (warmUpBeforeRecall && first == inputStart)
        {
            p->stop_processing(p);
            instance.processing = false;
            restore(instance, h, *activeState);
            result.state = save(instance);
            require(!lat || lat->get(p) == result.latency, "Running recall changed latency");
            instance.processing = p->start_processing(p);
            require(instance.processing, "Restart after recall failed");
        }
        const auto n = static_cast<uint32_t>(std::min<std::size_t>(block, total - first));
        for (uint32_t k = 0; k < n; ++k)
            for (std::size_t ch = 0; ch < 2; ++ch)
            {
                float sample = 0;
                if (first + k >= inputStart && first + k - inputStart < frames)
                    std::memcpy(&sample, input.data() + ((first + k - inputStart)*2 + ch)*sizeof(float), sizeof(float));
                src.samples[0][ch][k] = sample;
            }
        clap_process_t process{};
        process.steady_time = static_cast<int64_t>(first);
        process.frames_count = n;
        process.audio_inputs = src.buffers.data();
        process.audio_outputs = dst.buffers.data();
        process.audio_inputs_count = static_cast<uint32_t>(src.buffers.size());
        process.audio_outputs_count = static_cast<uint32_t>(dst.buffers.size());
        process.in_events = &eventsIn;
        process.out_events = &eventsOut;
#if defined(ADI_CLAP_WINDOWS_AUDIT)
        audit.prepare(process, first);
#endif
        require(p->process(p, &process) != CLAP_PROCESS_ERROR, "process failed");
        for (uint32_t k = 0; k < n; ++k)
            if (first + k >= inputStart + result.latency)
                for (std::size_t ch = 0; ch < 2; ++ch)
                    std::memcpy(result.pcm.data() + ((first + k - inputStart - result.latency)*2 + ch)*sizeof(float),
                                &dst.samples[0][ch][k], sizeof(float));
        h.drain(p);
    }
    p->stop_processing(p);
    instance.processing = false;
    p->deactivate(p);
    instance.active = false;
}

static const char* selectDescriptor(const clap_plugin_factory_t* factory, const char* requested)
{
    const auto count = factory->get_plugin_count(factory);
    require(count > 0, "Module contains no effects");
    require(count == 1 || requested != nullptr, "A multi-effect module requires --id");
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* descriptor = factory->get_plugin_descriptor(factory, i);
        require(descriptor && descriptor->id, "Missing effect descriptor");
        if (requested == nullptr || std::strcmp(descriptor->id, requested) == 0)
            return descriptor->id;
    }
    throw std::runtime_error(std::string("Unknown effect ID: ") + requested);
}

static void initialise(Instance& instance, Host& h, const clap_plugin_factory_t* factory, const char* id)
{
    instance.api = factory->create_plugin(factory, &h.api, id);
    const auto* p = instance.api;
    require(p && p->init(p), "Failed to initialise instance");
    h.drain(p);
}

static void checkStateContract(const clap_plugin_factory_t* factory, const fs::path& dir, const char* id)
{
    Host host;
    Instance instance;
    initialise(instance, host, factory, id);
    const auto* p = instance.api;
    const auto* extension = static_cast<const clap_plugin_state_t*>(p->get_extension(p, CLAP_EXT_STATE));
    require(extension, "Missing state extension");
    const auto factoryState = save(instance);
    const auto stored = read(dir / "state.in");
    restore(instance, host, stored);
    const auto working = save(instance);
    require(working != factoryState, "Fixture does not change state");

    const std::array<Bytes, 4> invalid{
        Bytes{}, {'j', 'u', 'n', 'k'}, Bytes(stored.begin(), stored.begin() + stored.size() / 2),
        read(dir / "foreign.in")
    };
    for (const auto& bytes : invalid)
    {
        SourceStream source{bytes};
        require(!extension->load(p, &source.api), "Invalid state reported success");
        host.drain(p);
        require(save(instance) == working, "Rejected state changed the previous state");
    }
    restore(instance, host, factoryState);
    require(save(instance) == factoryState, "Valid factory recall changed its state");
    restore(instance, host, stored);
    require(save(instance) == working, "Valid preset recall changed its state");

    if (fs::exists(dir / "legacy.in"))
    {
        restore(instance, host, factoryState);
        restore(instance, host, read(dir / "legacy.in"));
        const auto upgraded = save(instance);
        require(upgraded != factoryState, "Legacy state was ignored");
        restore(instance, host, factoryState);
        restore(instance, host, upgraded);
        require(save(instance) == upgraded, "Upgraded state did not round-trip");
        write(dir / "upgraded.out", upgraded);
    }
}

static Render render(const clap_plugin_factory_t* factory, const Bytes& input, const std::optional<Bytes>& state,
                     double rate, uint32_t block, Recall recall, const char* id)
{
    Host h;
    Instance instance;
    initialise(instance, h, factory, id);
    const auto* p = instance.api;
    const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(p->get_extension(p, CLAP_EXT_AUDIO_PORTS));
    require(ports, "Missing audio ports");
    if (recall == Recall::afterDefault)
    {
        Render discarded;
        processAudio(instance, h, ports, Bytes(512 * 2 * sizeof(float), 0), 44100, 512, discarded);
    }
    const bool activeRecall = recall == Recall::active || recall == Recall::running;
    require(!activeRecall || state.has_value(), "Active recall requires a preset");
    if (state && !activeRecall)
        restore(instance, h, *state);
    Render result;
    result.state = save(instance);
    const Bytes* activeState = activeRecall ? &*state : nullptr;
    processAudio(instance, h, ports, input, rate, block, result, activeState, recall == Recall::running);
    return result;
}

// A host may change its device clock without replacing the effect or reloading its state.
static void cycleRates(const clap_plugin_factory_t* factory, const fs::path& dir, const char* id)
{
    Host host;
    Instance retained;
    initialise(retained, host, factory, id);
    const auto* p = retained.api;
    const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(p->get_extension(p, CLAP_EXT_AUDIO_PORTS));
    require(ports, "Missing audio ports");
    if (fs::exists(dir / "state.in"))
        restore(retained, host, read(dir / "state.in"));
    const auto settings = save(retained);
    const std::array<int, 11> rates{44100, 768000, 48000, 705600, 88200, 384000,
                                    96000, 352800, 176400, 192000, 44100};
    for (const auto rate : rates)
    {
        const auto input = read(dir / (std::to_string(rate) + ".f32"));
        Render continued;
        processAudio(retained, host, ports, input, rate, 257, continued);
        const auto fresh = render(factory, input, settings, rate, 257, Recall::fresh, id);
        require(save(retained) == settings, "Rate switch changed saved parameters");
        require(continued.latency == fresh.latency, "Rate switch left stale latency");
        double peakError = 0.0;
        double outputPeak = 0.0;
        for (std::size_t pos = 0; pos < input.size(); pos += sizeof(float))
        {
            float actual, expected;
            std::memcpy(&actual, continued.pcm.data() + pos, sizeof(float));
            std::memcpy(&expected, fresh.pcm.data() + pos, sizeof(float));
            require(std::isfinite(actual) && std::isfinite(expected), "Non-finite output on rate switch");
            peakError = std::max(peakError, std::abs(static_cast<double>(actual) - expected));
            outputPeak = std::max(outputPeak, std::abs(static_cast<double>(actual)));
        }
        std::cout << rate << ' ' << continued.latency << ' ' << outputPeak << ' ' << peakError << '\n';
    }
}

int main(int argc, char** argv)
{
    try
    {
        const char* requested = nullptr;
        if (argc >= 4 && std::strcmp(argv[argc - 2], "--id") == 0)
        {
            requested = argv[argc - 1];
            argc -= 2;
        }
        require(argc >= 3, "Expected a module and a command or sample rate");
        Library module(fs::absolute(argv[1]));
        const auto* factory = static_cast<const clap_plugin_factory_t*>(module.entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
        require(factory != nullptr, "No factory");
        if (argc == 3 && std::strcmp(argv[2], "--list-ids") == 0)
        {
            const auto count = factory->get_plugin_count(factory);
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto* descriptor = factory->get_plugin_descriptor(factory, i);
                require(descriptor && descriptor->id, "Missing effect descriptor");
                std::cout << descriptor->id << '\n';
            }
            return 0;
        }
        const char* id = selectDescriptor(factory, requested);
        if (argc == 4 && std::string(argv[2]) == "--cycle-rates")
        {
            cycleRates(factory, argv[3], id);
            return 0;
        }
        if (argc == 4 && std::string(argv[2]) == "--check-state")
        {
            checkStateContract(factory, argv[3], id);
            return 0;
        }
        require(argc == 5 || argc == 6, "Usage: suite-clap-render module rate block directory [recall option] [--id effect-id]");
        auto recall = Recall::fresh;
        if (argc == 6)
        {
            const std::string option(argv[5]);
            if (option == "--prime-default") recall = Recall::afterDefault;
            else if (option == "--active-preset") recall = Recall::active;
            else if (option == "--running-preset") recall = Recall::running;
            else throw std::runtime_error("Unknown recall sequence");
        }
        const fs::path dir(argv[4]);
        const auto rate = std::stod(argv[2]);
        const auto size = std::stoul(argv[3]);
        require(std::isfinite(rate) && rate > 0.0 && rate <= 768000.0 && size > 0 && size <= 16384, "Invalid process specification");
        std::optional<Bytes> saved;
        if (fs::exists(dir / "state.in")) saved = read(dir / "state.in");
        const auto input = read(dir / "input.f32");
        const auto first = render(factory, input, saved, rate, static_cast<uint32_t>(size), recall, id);
        const auto second = render(factory, input, first.state, rate, static_cast<uint32_t>(size), recall, id);
        require(first.pcm == second.pcm && first.latency == second.latency && first.state == second.state,
                "CLAP save/reopen changed PCM, reported latency or state");
        write(dir / "output.f32", first.pcm);
        write(dir / "state.out", first.state);
        std::cout << first.latency << '\n';
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

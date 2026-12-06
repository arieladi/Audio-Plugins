#pragma once

// Compiled only in the dedicated Windows diagnostic host.
class CallbackAudit
{
public:
    CallbackAudit(const clap_plugin_t* plugin, uint32_t blockSize) : block(blockSize)
    {
        if (!GetEnvironmentVariableA("ADI_CLAP_PROBE_AUTOMATE", nullptr, 0))
            return;
        const auto* params = static_cast<const clap_plugin_params_t*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
        if (!params)
            throw std::runtime_error("Missing CLAP parameters");
        for (uint32_t i = 0; i < params->count(plugin); ++i)
        {
            if (!params->get_info(plugin, i, &parameter))
                continue;
            if ((parameter.flags & CLAP_PARAM_IS_AUTOMATABLE) == 0
                || (parameter.flags & (CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_STEPPED)) != 0)
                continue;
            automate = true;
            event.header.size = sizeof(event);
            event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            event.header.type = CLAP_EVENT_PARAM_VALUE;
            event.param_id = parameter.id;
            event.cookie = parameter.cookie;
            event.note_id = -1;
            event.port_index = -1;
            event.channel = -1;
            event.key = -1;
            std::cout << "Automating " << parameter.name << std::endl;
            return;
        }
        throw std::runtime_error("No automatable continuous parameter");
    }

    void prepare(clap_process_t& process, std::size_t first)
    {
        if (automate)
        {
            const auto normalized = (first / block) % 2 ? 0.47 : 0.53;
            event.value = parameter.min_value + normalized * (parameter.max_value - parameter.min_value);
            process.in_events = &events;
        }
        if (first == block * 32u || first == block * 33u || first == block * 49u)
        {
            if (!IsDebuggerPresent())
                throw std::runtime_error("The callback audit requires the console debugger");
            DebugBreak();
            // A known host-only lock and heap pair verify both probes at each interval.
            CRITICAL_SECTION control{};
            InitializeCriticalSection(&control);
            EnterCriticalSection(&control);
            LeaveCriticalSection(&control);
            DeleteCriticalSection(&control);
            auto* memory = HeapAlloc(GetProcessHeap(), 0, 48);
            if (!memory || !HeapFree(GetProcessHeap(), 0, memory))
                throw std::runtime_error("Failed heap positive control");
        }
    }

private:
    uint32_t block;
    bool automate{};
    clap_param_info_t parameter{};
    clap_event_param_value_t event{};
    clap_input_events_t events{
        &event, [](const clap_input_events_t*) -> uint32_t { return 1; },
        [](const clap_input_events_t* input, uint32_t index) -> const clap_event_header_t* {
            return index ? nullptr : &static_cast<const clap_event_param_value_t*>(input->ctx)->header;
        }
    };
};

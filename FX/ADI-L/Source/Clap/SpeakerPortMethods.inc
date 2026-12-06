// Member overrides for the suite's pinned CLAP wrapper.
    adil::clapPorts::Order speakerOrder{adil::clapPorts::nativeOrder};
    bool audioPortsInfo(uint32_t index, bool input, clap_audio_port_info_t* info) const noexcept override
    {
        return adil::clapPorts::readInfo(*processor, index, input, info);
    }

    bool implementsAudioPortsConfig() const noexcept override { return true; }
    uint32_t audioPortsConfigCount() const noexcept override
    {
        return static_cast<uint32_t>(adil::clapPorts::configurations().size());
    }
    bool audioPortsGetConfig(uint32_t index, clap_audio_ports_config_t* info) const noexcept override
    {
        return adil::clapPorts::readConfiguration(index, info);
    }
    bool audioPortsSetConfig(clap_id id) noexcept override
    {
        if (isActive() || !adil::clapPorts::select(*processor, id)) return false;
        speakerOrder = adil::clapPorts::nativeOrder;
        return true;
    }

    bool implementsSurround() const noexcept override { return true; }
    bool isChannelMaskSupported(uint64_t mask) const noexcept override
    {
        for (const auto& choice : adil::clapPorts::configurations())
            if (mask != 0 && mask == adil::clapPorts::speakerMask(choice.channels)) return true;
        return false;
    }
    uint32_t getChannelMap(bool input, uint32_t port, uint8_t* map, uint32_t capacity) const noexcept override
    {
        if (!map || port >= static_cast<uint32_t>(processor->getBusCount(input))) return 0;
        const auto& channels = processor->getBus(input, static_cast<int>(port))->getCurrentLayout();
        const auto size = static_cast<uint32_t>(channels.size());
        if (size > capacity) return 0;
        for (uint32_t i = 0; i < size; ++i)
            map[speakerOrder[i]] = adil::clapPorts::speaker(channels, static_cast<int>(i));
        return size;
    }

    bool implementsConfigurableAudioPorts() const noexcept override { return true; }
    bool configurableAudioPortsCanApplyConfiguration(const clap_audio_port_configuration_request_t* requests,
                                                     uint32_t count) const noexcept override
    {
        return !isActive() && adil::clapPorts::requested(*processor, speakerOrder, requests, count).has_value();
    }
    bool configurableAudioPortsApplyConfiguration(const clap_audio_port_configuration_request_t* requests,
                                                  uint32_t count) noexcept override
    {
        if (isActive()) return false;
        const auto selected = adil::clapPorts::requested(*processor, speakerOrder, requests, count);
        if (!selected || !processor->setBusesLayout(selected->layout)) return false;
        speakerOrder = selected->order;
        return true;
    }

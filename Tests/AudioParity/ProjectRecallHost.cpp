#include <juce_audio_processors_headless/juce_audio_processors_headless.h>

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
constexpr double fixtureRate = 48000.0;
constexpr int fixtureBlock = 256;

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

juce::OwnedArray<juce::PluginDescription> scan(juce::AudioPluginFormat& format, const juce::File& module)
{
    juce::OwnedArray<juce::PluginDescription> descriptions;
    format.findAllTypesForFile(descriptions, module.getFullPathName());
    require(descriptions.size() == 1, "Expected exactly one audio-effect class");
    return descriptions;
}

void configure(juce::AudioPluginInstance& instance)
{
    instance.setRateAndBufferSizeDetails(fixtureRate, fixtureBlock);
    instance.prepareToPlay(fixtureRate, fixtureBlock);
}

void setEditedState(juce::AudioPluginInstance& instance)
{
    const auto editName = instance.getName() == "ADI-Clip" ? "Input Gain" : "Amount";
    unsigned edits = 0;
    for (auto* parameter : instance.getParameters())
    {
        const auto name = parameter->getName(128);
        if (name != editName && name != "Mix")
            continue;
        const auto value = name == editName ? 0.72f : 0.63f;
        parameter->setValueNotifyingHost(value);
        require(std::abs(parameter->getValue() - value) < 0.02f, "Preset parameter write failed");
        ++edits;
    }
    require(edits == 2, "Expected gain or amount and mix controls");
}

void addLayout(juce::XmlElement& filter, juce::AudioPluginInstance& instance)
{
    auto* layout = filter.createNewChildElement("LAYOUT");
    for (const auto input : { true, false })
    {
        auto* buses = layout->createNewChildElement(input ? "INPUTS" : "OUTPUTS");
        for (int index = 0; index < instance.getBusCount(input); ++index)
        {
            auto* bus = buses->createNewChildElement("BUS");
            const auto channels = instance.getChannelLayoutOfBus(input, index);
            bus->setAttribute("index", index);
            bus->setAttribute("layout", channels.isDisabled() ? "disabled" : channels.getSpeakerArrangementAsString());
        }
    }
}

void saveGraph(const juce::File& file, juce::AudioPluginInstance& instance)
{
    juce::PluginDescription description;
    instance.fillInPluginDescription(description);
    juce::MemoryBlock state;
    instance.getStateInformation(state);
    require(state.getSize() > 0, "Empty plug-in state");
    juce::XmlElement graph("FILTERGRAPH");
    auto* filter = graph.createNewChildElement("FILTER");
    filter->setAttribute("uid", 1);
    filter->setAttribute("x", 0.5);
    filter->setAttribute("y", 0.5);
    filter->addChildElement(description.createXml().release());
    filter->createNewChildElement("STATE")->addTextElement(state.toBase64Encoding());
    addLayout(*filter, instance);
    require(graph.writeTo(file), "Could not save the project");
}

void recordParametersAndAudio(const juce::File& stem, juce::AudioPluginInstance& instance)
{
    juce::XmlElement values("PARAMETERS");
    for (auto* parameter : instance.getParameters())
    {
        auto* entry = values.createNewChildElement("PARAM");
        entry->setAttribute("name", parameter->getName(128));
        entry->setAttribute("value", static_cast<double>(parameter->getValue()));
    }
    values.setAttribute("latency", instance.getLatencySamples());
    require(values.writeTo(stem.withFileExtension(".xml")), "Could not save the parameter readback");
    require(instance.getMainBusNumInputChannels() == 2 && instance.getMainBusNumOutputChannels() == 2,
            "Expected stereo main buses");
    juce::AudioBuffer<float> audio(juce::jmax(instance.getTotalNumInputChannels(), instance.getTotalNumOutputChannels()), fixtureBlock);
    juce::MidiBuffer midi;
    juce::MemoryBlock rendered;
    double energy = 0.0;
    for (int block = 0; block < 240; ++block)
    {
        audio.clear();
        for (int channel = 0; channel < 2; ++channel)
            for (int frame = 0; frame < fixtureBlock; ++frame)
            {
                const auto t = static_cast<double>(block * fixtureBlock + frame) / fixtureRate;
                const auto freq = 1033.0 + 457.0 * channel;
                const auto angular = juce::MathConstants<double>::twoPi * t;
                audio.setSample(channel, frame, static_cast<float>(0.61 * std::sin(angular * freq) + 0.18 * std::sin(angular * freq * 3.0)));
            }
        instance.processBlock(audio, midi);
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto* data = audio.getReadPointer(channel);
            rendered.append(data, sizeof(float) * fixtureBlock);
            for (int frame = 0; frame < fixtureBlock; ++frame)
                energy += static_cast<double>(data[frame]) * data[frame];
        }
    }
    require(std::isfinite(energy) && energy > 1.0, "Silent or non-finite recall");
    require(stem.withFileExtension(".f32").replaceWithData(rendered.getData(), rendered.getSize()), "Could not save rendered audio");
}

int run(int argc, char** argv)
{
    require(argc == 5, "Usage: suite-project-recall save|open MODULE PROJECT.filtergraph OUTPUT_STEM");
    juce::ScopedJuceInitialiser_GUI messages;
    juce::VST3PluginFormatHeadless format;
    const auto mode = juce::String::fromUTF8(argv[1]);
    const juce::File module(juce::String::fromUTF8(argv[2]));
    const juce::File project(juce::String::fromUTF8(argv[3]));
    const juce::File output(juce::String::fromUTF8(argv[4]));
    juce::String error;
    std::unique_ptr<juce::AudioPluginInstance> instance;
    if (mode == "save")
    {
        const auto classes = scan(format, module);
        instance = format.createInstanceFromDescription(*classes[0], fixtureRate, fixtureBlock, error);
        require(instance != nullptr, "Unable to instantiate old module");
        configure(*instance);
        setEditedState(*instance);
        saveGraph(project, *instance);
        std::cout << "Saved " << classes[0]->name << " UID " << classes[0]->uniqueId << '\n';
    }
    else
    {
        require(mode == "open", "Expected save or open");
        auto xml = juce::XmlDocument::parse(project);
        require(xml && xml->hasTagName("FILTERGRAPH"), "Invalid project document");
        auto* node = xml->getChildByName("FILTER");
        require(node && node->getChildByName("PLUGIN") && node->getChildByName("STATE"), "Missing project fields");
        juce::PluginDescription saved;
        require(saved.loadFromXml(*node->getChildByName("PLUGIN")), "Invalid saved class");
        const juce::File storedModule(saved.fileOrIdentifier);
        require(storedModule == module || (module.isDirectory() && storedModule.isAChildOf(module)
                                           && storedModule.getFileName() == module.getFileName()),
                "Project module path changed");
        // Load the stored description before scanning the replacement, as a host
        // reopening a project with its old plug-in cache would.
        instance = format.createInstanceFromDescription(saved, fixtureRate, fixtureBlock, error);
        const bool openedDirectly = instance != nullptr;
        const auto classes = scan(format, module);
        require(classes[0]->uniqueId == saved.uniqueId, "Plug-in class ID changed");
        if (!instance)
            instance = format.createInstanceFromDescription(*classes[0], fixtureRate, fixtureBlock, error);
        require(instance != nullptr, "Old project could not resolve its saved plug-in");
        configure(*instance);
        juce::MemoryBlock state;
        require(state.fromBase64Encoding(node->getChildByName("STATE")->getAllSubText()), "Invalid saved state");
        instance->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
        std::cout << "Saved name " << saved.name << ", current name " << classes[0]->name << ", class UID "
                  << saved.uniqueId << ", direct=" << openedDirectly << ", rescan=" << !openedDirectly << '\n';
    }
    recordParametersAndAudio(output, *instance);
    instance->releaseResources();
    return 0;
}
}

int main(int argc, char** argv)
{
    try { return run(argc, argv); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}

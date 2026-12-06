#pragma once
#include "CheckedStateProcessor.h"
#include "MidiLearn.h"

namespace adi
{
class MidiMappedProcessor : public CheckedStateProcessor
{
public:
    using CheckedStateProcessor::CheckedStateProcessor;

    void armMidiLearn(int index) { mappings.arm(index, getParameters().size()); }
    void cancelMidiLearn() { mappings.cancel(); }
    int pendingMidiLearn() const { return mappings.armedParameter(); }
    void clearMidiMappings() { mappings.clear(); mappingEdited.store(true); }
    int midiControllerFor(int index) const
    {
        for (int cc = 0; cc < MidiLearn::controllerCount; ++cc)
            if (mappings.mappingFor(cc) == index)
                return cc;
        return -1;
    }
    void clearMidiMapping(int index)
    {
        auto values = mappings.snapshot();
        for (int& entry : values)
            if (entry == index)
                entry = -1;
        mappings.restore(values);
        mappingEdited.store(true);
    }

    bool saveMidiMappings()
    {
        const auto file = mappingFile();
        if (file.getParentDirectory().createDirectory().failed()) return false;
        mappingEdited.exchange(false);
        juce::ValueTree tree("MidiProfile");
        storeMappings(tree);
        const auto xml = tree.createXml();
        juce::TemporaryFile temporary(file);
        if (xml && xml->writeTo(temporary.getFile()) && temporary.overwriteTargetFileWithTemporary())
            return true;
        mappingEdited.store(true);
        return false;
    }
    bool revertMidiMappings()
    {
        const auto file = mappingFile();
        MidiLearn::Mapping values;
        values.fill(-1);
        if (file.existsAsFile())
        {
            const auto xml = juce::XmlDocument::parse(file);
            if (!xml || !xml->hasTagName("MidiProfile")) return false;
            auto tree = juce::ValueTree::fromXml(*xml);
            if (!readMappings(tree, values) || tree.getNumChildren() != 0) return false;
        }
        mappings.restore(values);
        mappingEdited.store(false);
        return true;
    }
    void saveEditedMidiMappings()
    {
        if (mappingEdited.load()) (void)saveMidiMappings();
    }


protected:
    // Call only for incoming controller events. Normal audio blocks do no mapping work.
    bool applyController(int cc, int value)
    {
        const auto& parameters = getParameters();
        const int pending = mappings.armedParameter();
        const auto change = mappings.controller(cc, value, parameters.size());
        if (pending >= 0 && change.parameterIndex == pending) mappingEdited.store(true);
        if (change.parameterIndex < 0)
            return false;
        auto* target = parameters.getUnchecked(change.parameterIndex);
        if (target->getValue() == change.normalised)
            return false;
        target->setValueNotifyingHost(change.normalised);
        return true;
    }
    void storeMappings(juce::ValueTree& tree) const
    {
        juce::ValueTree saved("MidiMappings");
        const auto values = mappings.snapshot();
        for (int cc = 0; cc < MidiLearn::controllerCount; ++cc)
        {
            const int index = values[static_cast<std::size_t>(cc)];
            if (index >= 0 && index < getParameters().size())
                saved.setProperty("cc" + juce::String(cc), getParameterID(index), nullptr);
        }
        if (saved.getNumProperties() != 0)
            tree.appendChild(saved, nullptr);
    }
    bool readMappings(juce::ValueTree& tree, MidiLearn::Mapping& result) const
    {
        result.fill(-1);
        const auto saved = tree.getChildWithName("MidiMappings");
        if (!saved.isValid())
            return true;
        if (saved.getNumChildren() || saved.getNumProperties() > MidiLearn::controllerCount)
            return false;
        for (int j = 0; j < saved.getNumProperties(); ++j)
        {
            const auto key = saved.getPropertyName(j);
            const auto suffix = key.toString().substring(2);
            const int cc = suffix.getIntValue();
            if (cc < 0 || cc >= MidiLearn::controllerCount || key.toString() != "cc" + juce::String(cc))
                return false;
            const auto id = saved[key].toString();
            int index = 0;
            while (index < getParameters().size() && getParameterID(index) != id)
                ++index;
            if (index >= getParameters().size())
                return false;
            result[static_cast<std::size_t>(cc)] = index;
        }
        tree.removeChild(saved, nullptr);
        return true;
    }
    void restoreProjectMappings(const MidiLearn::Mapping& values)
    {
        mappings.restore(values);
        mappingEdited.store(false);
    }
    MidiLearn mappings;
private:
    juce::File mappingFile() const
    {
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("ADI").getChildFile(getName()).getChildFile("MidiMappings.xml");
    }
    std::atomic<bool> mappingEdited{false};
    juce::String getParameterID(int index) const
    {
        if (auto* target = dynamic_cast<juce::AudioProcessorParameterWithID*>(getParameters()[index]))
            return target->paramID;
        return {};
    }
};
}

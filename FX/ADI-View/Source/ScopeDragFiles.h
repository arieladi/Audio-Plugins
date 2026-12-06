// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ScopeWaveFile.h"
#include "ScopeWaveHistory.h"
#include <atomic>

namespace adi::view {
struct ScopeDragLane {
    juce::String name;
    ScopeWaveLayer audio;
    double sampleRate{};
    ScopeAudioRange range;
};

// A host can keep referring to the dropped files after the editor or the song
// closes. A canceled drag leaves neither incomplete files nor a new directory.
class ScopeDragFiles {
public:
    ~ScopeDragFiles() {
        if (handedToHost || !ownsFolder) return;
        for (const auto& name:paths) juce::File(name).deleteFile();
        folder.deleteFile();
    }
    bool prepare(const juce::File& root,std::span<const ScopeDragLane> selected,const std::atomic<bool>& canceled) {
        if (ownsFolder || selected.empty() || canceled.load()) return false;
        folder=root.getChildFile(juce::Uuid().toString());
        if (folder.exists() || folder.createDirectory().failed()) return false;
        ownsFolder=true;
        for (const auto& lane:selected) {
            if (canceled.load() || !lane.audio.wave) return false;
            auto name=juce::File::createLegalFileName(lane.name).substring(0,96).trim();
            if (name.isEmpty()) name="Scope";
            const auto label=juce::String(paths.size()+1).paddedLeft('0',2)+" "+name;
            const auto file=folder.getChildFile(label+".wav");
            if (!writeScopeWave(file,lane.sampleRate,lane.audio.channel,*lane.audio.wave,lane.range)) return false;
            paths.add(file.getFullPathName());
        }
        ready=!canceled.load();
        return ready;
    }
    bool handOff(const std::function<bool(const juce::StringArray&)>& launch) {
        if (!ready || handedToHost || !launch(paths)) return false;
        handedToHost=true;
        return true;
    }
private:
    juce::File folder;
    juce::StringArray paths;
    bool handedToHost{},ownsFolder{},ready{};
};
}

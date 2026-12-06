#pragma once

namespace adi::view
{
inline constexpr char sendName[] = "ADI-View Send";
inline constexpr char sendClapId[] = "audio.adi.view-send";
inline constexpr unsigned sendVstCode = 0x41647673; // Advs
// JUCE instantiates a processor through a parameterless factory. Scope the
// choice to the constructing thread so simultaneous host scans cannot swap it.
inline thread_local bool constructingSend = false;
struct HostTrackRole
{
    virtual ~HostTrackRole() = default;
    virtual void setMasterTrack(bool) = 0;
};
}

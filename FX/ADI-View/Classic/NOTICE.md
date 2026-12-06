# Classic Scope

The acquisition, original faceplate, filmstrips, waveform ruler and controls derive from [s(M)exoscope](https://github.com/hollance/sMexoscope), revision caa10448df6c923bb5bc0f099a4bad4bc705c09d. Bram de Jong and Sean M. Costello designed the original scope. Matthijs Hollemans ported it to JUCE. See the included GPL version 3 license and upstream credits in README-upstream.md.

ADI embeds the scope in a resizable pane, feeds it read-only samples on a display worker, and publishes immutable traces. The host saves normalized controls with the pane. The holdoff counter saturates above its largest usable threshold.

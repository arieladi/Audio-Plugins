#pragma once
// Where everything sits in the window, in pixels of the window at 100 %. The window is
// 826 x 428 with the expert panel closed and 826 x 600 with it open (the panel is 172 high and
// opens between the main area and the bottom strip).
namespace adig::layout
{
constexpr int width = 826, height = 428, expertHeight = 172;
constexpr int topBar = 47;         // top strip: 0 .. 47
constexpr int mainBottom = 395;    // main area: 47 .. 395, then the expert panel or the bottom strip
constexpr int bottomBar = 33;      // bottom strip height

struct Dial
{
    int x, y, radius;   // centre and outer radius (the arc); the disk is a little smaller
    int labelY, nameY;  // the range ends, the name
};
// Left: threshold with ratio and range beneath it.
constexpr Dial thresholdDial{114, 136, 63, 207, 225};
constexpr Dial ratioDial{58, 300, 42, 350, 366};
constexpr Dial rangeDial{169, 300, 42, 350, 366};
// Right: the style button over attack and release; hold, knee and look-ahead beside them.
constexpr int styleX = 608, styleY = 64, styleW = 96, styleH = 26;
constexpr Dial attackDial{657, 158, 42, 208, 225};
constexpr Dial releaseDial{657, 300, 42, 350, 366};
constexpr Dial holdDial{766, 92, 33, 133, 149};
constexpr Dial kneeDial{766, 203, 33, 241, 258};
constexpr Dial aheadDial{766, 311, 33, 349, 366};
constexpr int aheadSwitchX = 808, aheadSwitchY = 283, aheadSwitchR = 9;

// Centre: the level display. Levels run 4 pixels per dB, 0 dB at y 86; the transfer curve's
// input axis runs from x 311 (-60 dB) to x 551 (0 dB).
// The display has no frame: its field and the scrolling levels fade in from x 183 (under the
// threshold and range dials) over historyFade pixels.
constexpr int displayX = 183, displayY = 52, displayRight = 598, displayBottom = 392;
constexpr float zeroY = 86.f, pixelsPerDb = 4.f, transferLeft = 311.f, transferRight = 551.f;
constexpr int historyLeft = 183, historyRight = 562, historyFade = 45;
constexpr int axisLabelY = 349, scaleRight = 563;
constexpr int meterX = 566, meterW = 25, meterTop = 67, meterBottom = 389, peakY = 57;
constexpr int displaySwitchX = 553, displaySwitchY = 347;
constexpr int expertX = 347, expertY = 371, expertW = 130, expertH = 23;

// Top strip.
constexpr int undoX = 395, redoX = 427, abX = 463, copyX = 502, previousX = 541, nameLeft = 553, nameRight = 745,
              nextX = 757, helpX = 796;

// Bottom strip (x positions).
constexpr int learnLight = 14, learnLeft = 6, learnRight = 114, learnMenuLeft = 118, learnMenuRight = 146;
constexpr int qualityLeft = 170, qualityValue = 283, qualityRight = 336;
constexpr int channelLeft = 344, channelValue = 458, channelRight = 540;
constexpr int bypassLeft = 566, bypassRight = 604;
constexpr int inputLeft = 626, inputRight = 712, outputLeft = 727, outputRight = 820;

// Expert panel (y from the top of the panel).
constexpr int sideKnobY = 77, sideRing = 41, sideDisk = 25, sideTopLabelY = 26, sideEndsY = 126, sideNameY = 144;
constexpr int gainLeftX = 65, gainRightX = 194, wetX = 631, dryX = 760;
constexpr int sideLabelLeft = 305, sideLabelRight = 384, sideLabelY = 46;
constexpr int switchLeft = 399, switchMiddle = 458, switchRight = 516, switchTop = 33, switchBottom = 59;
constexpr int keyBarLeft = 276, keyBarRight = 549, keyBarTop = 77, keyBarBottom = 105, keyLabelY = 125;
constexpr int auditionLeft = 363, auditionRight = 460, auditionTop = 125, auditionBottom = 151;

// The pop-up panels of the input and output levels (above the bottom strip).
constexpr int panelW = 132, panelH = 140;
} // namespace adig::layout

#pragma once

#include "EngineBank.h"
#include "BlockEngine.h"
#include "Latency.h"
#include "StylePrograms.h"

namespace adil
{
inline Frame processStyle(Style style, EngineBank& engine, const adil::programs::Controls& controls,
                          const Frame& audio, const Frame& key)
{
    switch (style)
    {
        case Style::transparent: return adil::programs::processTransparent(engine, controls, audio, key);
        case Style::punchy: return adil::programs::processPunchy(engine, controls, audio, key);
        case Style::dynamic: return adil::programs::processDynamic(engine, controls, audio, key);
        case Style::allround: return adil::programs::processAllround(engine, controls, audio, key);
        case Style::aggressive: return adil::programs::processAggressive(engine, controls, audio, key);
        case Style::modern: return adil::programs::processModern(engine, controls, audio, key);
        case Style::bus: return adil::programs::processBus(engine, controls, audio, key);
        case Style::safe: return adil::programs::processSafe(engine, controls, audio, key);
        default: throw std::invalid_argument("Unknown engine");
    }
}
template<typename Blocks>
inline blocked::Frame processStyleBlock(Style style, Blocks& engine, const blocked::Controls& controls,
                          const blocked::Frame& audio, const blocked::Frame& key)
{
    switch (style)
    {
        case Style::transparent: return engine.capture(adil::programs::processTransparent(engine, controls, audio, key));
        case Style::punchy: return engine.capture(adil::programs::processPunchy(engine, controls, audio, key));
        case Style::dynamic: return engine.capture(adil::programs::processDynamic(engine, controls, audio, key));
        case Style::allround: return engine.capture(adil::programs::processAllround(engine, controls, audio, key));
        case Style::aggressive: return engine.capture(adil::programs::processAggressive(engine, controls, audio, key));
        case Style::modern: return engine.capture(adil::programs::processModern(engine, controls, audio, key));
        case Style::bus: return engine.capture(adil::programs::processBus(engine, controls, audio, key));
        case Style::safe: return engine.capture(adil::programs::processSafe(engine, controls, audio, key));
        default: throw std::invalid_argument("Unknown engine");
    }
}
}

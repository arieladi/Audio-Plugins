// Original display implementation. Audio processing is independent of this view.
#include "DisplayHistory.h"

class ADILAudioProcessorEditor::MeterDisplay final : public juce::Component
{
public:
    explicit MeterDisplay(ADILAudioProcessor& p) : processor(p)
    {
        setTitle("Level history and meters");
        setComponentID("historyDisplay");
        columns.reserve(2048); tags.reserve(128); frames.reserve(2048);
        processor.enableDisplayHistory(processor.value(adil::displayMode) < 4.f);
        for (auto* button : {&timeButton, &rangeButton, &targetButton, &pauseButton, &clearButton})
            addChildComponent(*button);
        rangeButton.setComponentID("loudnessRange");
        targetButton.setComponentID("loudnessTarget");
        timeButton.setComponentID("loudnessTime");
        pauseButton.setTitle("Pause loudness recording");
        clearButton.setTitle("Reset loudness measurement");
        pauseButton.setComponentID("pauseLoudness");
        clearButton.setComponentID("clearLoudness");
        timeButton.onClick = [this] { timeMenu(); };
        rangeButton.onClick = [this] { rangeMenu(); };
        targetButton.onClick = [this] { targetMenu(); };
        pauseButton.onClick = [this] { set(adil::loudnessRecording, processor.value(adil::loudnessRecording) < .5f ? 1.f : 0.f); };
        clearButton.onClick = [this] { processor.resetLoudness(); snapshot = processor.meters(); repaint(loudArea); };
    }
    ~MeterDisplay() override { processor.enableDisplayHistory(false); }
    bool processingFailed() const noexcept { return snapshot.processingError; }
    void clear() { history.reset(displayTime, graph.getWidth()); processor.resetMeters(); repaint(); }
    void resized() override
    {
        auto area = getLocalBounds().reduced(12);
        area.removeFromTop(18);
        auto loud = scale() == adil::display::Scale::loudness;
        loudArea = loud ? area.removeFromRight(172) : juce::Rectangle<int>{};
        channels = area.removeFromRight(70); area.removeFromRight(8);
        graph = area.toFloat(); graph.removeFromRight(36); graph.removeFromTop(12); graph.removeFromBottom(16);
        for (auto* b : {&timeButton,&rangeButton,&targetButton,&pauseButton,&clearButton}) b->setVisible(loud);
        if (loud)
        {
            rangeButton.setBounds(loudArea.getX()+6,loudArea.getY(),160,22);
            targetButton.setBounds(loudArea.getX()+6,loudArea.getBottom()-98,160,21);
            timeButton.setBounds(loudArea.getX()+30,loudArea.getBottom()-25,113,23);
            pauseButton.setBounds(loudArea.getX()+2,loudArea.getBottom()-25,26,23);
            clearButton.setBounds(loudArea.getRight()-27,loudArea.getBottom()-25,25,23);
        }
        if (!historyInitialized && graph.getWidth() > 0)
        {
            history.reset(displayTime, graph.getWidth());
            historyInitialized = true;
        }
        gridCache = {};
    }
    void update()
    {
        const auto previousSnapshot = snapshot;
        snapshot = processor.meters();
        const bool metersChanged = previousSnapshot.outputPeak != snapshot.outputPeak
            || previousSnapshot.truePeak != snapshot.truePeak
            || previousSnapshot.heldOutputPeak != snapshot.heldOutputPeak
            || previousSnapshot.heldTruePeak != snapshot.heldTruePeak
            || previousSnapshot.clipping != snapshot.clipping
            || previousSnapshot.gainReduction != snapshot.gainReduction
            || previousSnapshot.heldGainReduction != snapshot.heldGainReduction
            || previousSnapshot.momentaryLUFS != snapshot.momentaryLUFS
            || previousSnapshot.shortTermLUFS != snapshot.shortTermLUFS
            || previousSnapshot.integratedLUFS != snapshot.integratedLUFS
            || previousSnapshot.loudnessRange != snapshot.loudnessRange
            || previousSnapshot.maxMomentaryLUFS != snapshot.maxMomentaryLUFS
            || previousSnapshot.maxShortTermLUFS != snapshot.maxShortTermLUFS;
        const int modeNow=int(processor.value(adil::displayMode));
        const bool modeChanged=modeNow!=paintedMode;paintedMode=modeNow;
        const int selectedScale = (int)processor.value(adil::visualizationScale);
        if (selectedScale != previousScale) { previousScale = selectedScale; resized(); }
        const double wallNow = clock();
        const double elapsed = lastWall > 0 ? juce::jlimit(0.0,.1,wallNow-lastWall) : 0;
        lastWall = wallNow;
        processor.enableDisplayHistory(processor.value(adil::displayMode) < 4.f);
        history.setMode(static_cast<adil::display::Mode>((int)processor.value(adil::displayMode)));
        frames.clear(); adil::DisplayFrame frame;
        while (processor.popDisplayFrame(frame)) frames.push_back(frame);
        const bool paused = processor.value(adil::meterPause) >= .5f;
        const bool previouslyMoving = moving;
        moving = !paused && std::any_of(frames.begin(),frames.end(),[](const auto& f){return f.inputPeak > 1.e-8f || f.outputPeak > 1.e-5f;});
        if (moving) displayTime += elapsed;
        const double now = displayTime;
        if (moving)
        {
            if (!frames.empty())
            {
                const auto& last = frames.back();
                const double end = last.endSeconds();
                timeOffset = now - end;
                mapped = true; lastAudioEnd = end; lastEpoch = last.epoch;
                for (const auto& f : frames)
                {
                    const float loudness = loudnessValue(f.momentaryLUFS,f.shortTermLUFS,f.integratedLUFS);
                    history.pushFrame(f, timeOffset, loudness);
                }
            }
            history.advance(now,graph.getWidth());
        }
        else mapped = false;
        if (scale() == adil::display::Scale::loudness)
        {
            const char* names[] = {"Momentary", "Short Term", "Integrated"};
            timeButton.setButtonText(names[juce::jlimit(0,2,(int)processor.value(adil::loudnessTime))]);
            rangeButton.setButtonText(juce::String(processor.value(adil::loudnessHeadroom) < .5f ? "+9" : "+18")
                + (processor.value(adil::loudnessRelative) < .5f ? " LU / Absolute" : " LU / Relative"));
            targetButton.setButtonText("Target " + juce::String(processor.value(adil::loudnessTarget),0) + " LUFS");
            pauseButton.setToggleState(processor.value(adil::loudnessRecording) < .5f,juce::dontSendNotification);
        }
        const std::array<float,6> settings {processor.value(adil::truePeakMeter), processor.value(adil::loudnessTime),
            processor.value(adil::loudnessRelative),processor.value(adil::loudnessTarget),processor.value(adil::loudnessHeadroom),
            processor.value(adil::output)};
        if (moving || previouslyMoving || metersChanged || modeChanged || selectedScale != paintedScale || settings != paintedSettings) repaint();
        paintedSettings = settings;
        paintedScale = selectedScale;
    }
    bool isMoving() const noexcept { return moving; }
    void paint(juce::Graphics& g) override
    {
        ensureGrid(); g.drawImageAt(gridCache,0,0);
        if (history.enabled())
        {
            juce::Graphics::ScopedSaveState save(g);
            g.reduceClipRegion(graph.expanded(0,10).toNearestInt());
            history.render(columns,juce::jmax(1,(int)graph.getWidth()));
            drawOutput(g);
            drawFill(g,1,juce::Colour(0xffc9ccd4).withAlpha(.30f));
            drawFill(g,2,reductionColour.withAlpha(.30f));
            drawLine(g,2,reductionColour,1.3f);
            drawLine(g,3,foreground.withAlpha(.8f),1.f);
            if (scale() == adil::display::Scale::loudness) drawLoudnessCurve(g);
            const float head = graph.getX()+history.headX();
            g.setColour(reductionColour.withAlpha(.7f));
            g.drawHorizontalLine(juce::roundToInt(graph.getY()),graph.getX(),juce::jmin(head,graph.getRight()));
            if (moving && history.headVisible())
            {
                g.setColour(foreground.withAlpha(.45f));g.drawVerticalLine(juce::roundToInt(head),graph.getY(),graph.getBottom());
                juce::Path triangle;triangle.addTriangle(head-4,graph.getY()-7,head+4,graph.getY()-7,head,graph.getY()-1);g.fillPath(triangle);
            }
            history.labels(tags);
            float lastRight = -1000;
            for (const auto& tag : tags)
            {
                const float x = graph.getX()+tag.x;
                if (x < graph.getX() || x+46>graph.getRight() || x<lastRight+4) continue;
                const float yy = juce::jlimit(graph.getY()+3,graph.getBottom()-22,y(-tag.reductionDb)+7);
                g.setColour(reductionColour.withAlpha(tag.alpha*.94f));g.fillRoundedRectangle(x,yy,46,21,3);
                g.setColour(background.withAlpha(tag.alpha));g.setFont(juce::FontOptions(10.5f));
                g.drawText("-"+juce::String(tag.reductionDb,tag.reductionDb>=10?0:1)+" dB",juce::Rectangle<float>(x,yy,46,21),juce::Justification::centred);
                lastRight=x+46;
            }
        }
        drawMeters(g);
        if (scale()==adil::display::Scale::loudness) drawLoudness(g);
    }
private:
    static double clock() { return juce::Time::getMillisecondCounterHiRes()*.001; }
    adil::display::Scale scale() const { return static_cast<adil::display::Scale>(juce::jlimit(0,6,(int)processor.value(adil::visualizationScale))); }
    float y(float value) const { return graph.getY()+adil::display::levelY(value,scale())*graph.getHeight(); }
    float loudnessValue(float m,float s,float i) const { const int t=(int)processor.value(adil::loudnessTime);return t==0?m:t==1?s:i; }
    void set(adil::ParameterIndex index,float value) { processor.history.setValue(processor.parameter(index),value); }
    void menu(juce::PopupMenu m,juce::Component& anchor,std::function<void(int)> fn)
    {
        auto safe=juce::Component::SafePointer<MeterDisplay>(this);
        m.setLookAndFeel(&getLookAndFeel());
        m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&anchor).withParentComponent(this)
            .withPreferredPopupDirection(juce::PopupMenu::Options::PopupDirection::upwards),
            [safe,fn=std::move(fn)](int id){if(safe && id>0)fn(id);});
    }
    void timeMenu()
    {
        juce::PopupMenu m; const char* names[]={"Momentary","Short Term","Integrated"};
        for(int i=0;i<3;++i)m.addItem(i+1,names[i],true,(int)processor.value(adil::loudnessTime)==i);
        m.addSeparator();m.addItem(4,"Reset on playback",true,processor.value(adil::meterAutoReset)>.5f);
        menu(m,timeButton,[this](int id){if(id<=3)set(adil::loudnessTime,float(id-1));else set(adil::meterAutoReset,processor.value(adil::meterAutoReset)>.5f?0.f:1.f);});
    }
    void rangeMenu()
    {
        juce::PopupMenu m;m.addItem(1,"+9 LU",true,processor.value(adil::loudnessHeadroom)<.5f);m.addItem(2,"+18 LU",true,processor.value(adil::loudnessHeadroom)>.5f);
        m.addSeparator();m.addItem(3,"Absolute",true,processor.value(adil::loudnessRelative)<.5f);m.addItem(4,"Relative",true,processor.value(adil::loudnessRelative)>.5f);
        menu(m,rangeButton,[this](int id){set(id<=2?adil::loudnessHeadroom:adil::loudnessRelative,float(id<=2?id-1:id-3));});
    }
    void targetMenu()
    {
        juce::PopupMenu m;m.addItem(1,"-9 LUFS / CD");m.addItem(2,"-14 LUFS / Streaming");m.addItem(3,"-23 LUFS / EBU R128");m.addItem(4,"-24 LUFS / ATSC A/85");
        juce::PopupMenu custom;for(int n=-36;n<=-5;++n)custom.addItem(100-n,juce::String(n)+" LUFS",true,processor.value(adil::loudnessTarget)==n);m.addSubMenu("Custom target",custom);
        menu(m,targetButton,[this](int id){const float targets[]={-9,-14,-23,-24};set(adil::loudnessTarget,id<=4?targets[id-1]:float(100-id));});
    }
    void ensureGrid()
    {
        if(gridCache.isValid())return;
        gridCache=juce::Image(juce::Image::RGB,juce::jmax(1,getWidth()),juce::jmax(1,getHeight()),true);
        juce::Graphics g(gridCache);
        g.fillAll(background);
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xff17181c),0,0,juce::Colour(0xff0d0e11),0,float(getHeight()),false));
        auto screen = getLocalBounds().toFloat().reduced(.5f);
        g.fillRoundedRectangle(screen,7.f);
        g.setColour(raised); g.drawRoundedRectangle(screen,7.f,1.f);
        g.setFont(juce::FontOptions(9.5f));
        float previousLabel = -100.f;
        for(const auto& tick:adil::display::grid(scale()))
        {
            const float yy=graph.getY()+tick.y*graph.getHeight();g.setColour(juce::Colours::white.withAlpha(.07f));g.drawHorizontalLine(juce::roundToInt(yy),graph.getX(),graph.getRight());
            if (yy-previousLabel<9.5f) continue;
            previousLabel=yy;
            g.setColour(muted);g.drawText(juce::String(tick.label,0),juce::Rectangle<float>(graph.getRight()+3,yy-7,32,14),juce::Justification::centredLeft);
        }
        const int graphHeight=juce::jmax(1,juce::roundToInt(graph.getHeight()));
        outputRamp=juce::Image(juce::Image::ARGB,juce::jmax(1,juce::roundToInt(graph.getWidth())),graphHeight,true);
        juce::Graphics outputPaint(outputRamp);
        outputPaint.setGradientFill(juce::ColourGradient(signalBlue.withAlpha(.45f),0,0,signalBlue.withAlpha(.03f),0,float(graphHeight),false));
        outputPaint.fillRect(outputRamp.getBounds());
        const int meterHeight=juce::jmax(1,channels.getHeight()-32);
        meterRamp=juce::Image(juce::Image::RGB,juce::jmax(1,channels.getWidth()),meterHeight,false);
        juce::Graphics meterPaint(meterRamp);
        juce::ColourGradient levels(juce::Colour(0xff3fae5a),0,float(meterHeight),juce::Colour(0xffff5a4a),0,0,false);
        levels.addColour(.72,juce::Colour(0xffb9cf3f));
        levels.addColour(.90,juce::Colour(0xfff2a93b));
        meterPaint.setGradientFill(levels);meterPaint.fillRect(meterRamp.getBounds());
    }
    float value(const adil::display::Column& c,int layer) const {return layer==0?c.outputDb:layer==1?c.inputDb:layer==2?-c.reductionDb:layer==3?c.rmsDb:c.loudnessDb;}
    void drawOutput(juce::Graphics& g)
    {
        auto& outline = renderPaths[0];
        auto& area = renderPaths[7];
        outline.clear();
        area.clear();
        bool open = false;
        float firstX = 0, lastX = 0;
        const auto close = [&]
        {
            if (!open) return;
            area.lineTo(lastX, graph.getBottom());
            area.lineTo(firstX, graph.getBottom());
            area.closeSubPath();
            open = false;
        };
        for (const auto& column : columns)
        {
            if (!column.valid) { close(); continue; }
            lastX = graph.getX() + column.x;
            const float level = y(column.outputDb);
            if (!open)
            {
                firstX = lastX;
                area.startNewSubPath(lastX, level);
                outline.startNewSubPath(lastX, level);
                open = true;
            }
            else
            {
                area.lineTo(lastX, level);
                outline.lineTo(lastX, level);
            }
        }
        close();
        g.setTiledImageFill(outputRamp, juce::roundToInt(graph.getX()), juce::roundToInt(graph.getY()), 1.f);
        g.fillPath(area);
        g.setColour(signalBlue.withAlpha(.75f));
        g.strokePath(outline, juce::PathStrokeType(1.f));
    }
    void drawFill(juce::Graphics& g,int layer,juce::Colour colour)
    {
        auto& p=renderPaths[static_cast<size_t>(layer)];p.clear();bool open=false;size_t first=0;
        auto close=[&](size_t last){if(!open)return;for(size_t j=last+1;j>first;){--j;const auto& c=columns[j];p.lineTo(graph.getX()+c.x,layer==2?graph.getY():y(c.outputDb));}p.closeSubPath();open=false;};
        for(size_t i=0;i<columns.size();++i){const auto& c=columns[i];if(!c.valid){if(i)close(i-1);continue;}
            float yy=y(value(c,layer));if(layer==1){yy=juce::jmin(yy,y(c.outputDb));if(c.inputDb>0)yy=graph.getY()-6;}
            const float x=graph.getX()+c.x;if(!open){first=i;p.startNewSubPath(x,yy);open=true;}else p.lineTo(x,yy);}
        if(!columns.empty())close(columns.size()-1);
        g.setColour(colour);
        g.fillPath(p);
    }
    void drawLine(juce::Graphics& g,int layer,juce::Colour colour,float thickness)
    {
        auto& p=renderPaths[static_cast<size_t>(layer)];p.clear();bool open=false;for(const auto& c:columns){if(!c.valid){open=false;continue;}const auto xx=graph.getX()+c.x,yy=y(value(c,layer));if(!open){p.startNewSubPath(xx,yy);open=true;}else p.lineTo(xx,yy);}g.setColour(colour);g.strokePath(p,juce::PathStrokeType(thickness));
    }
    void drawLoudnessCurve(juce::Graphics& g)
    {
        auto& fill=renderPaths[4];auto& below=renderPaths[5];auto& above=renderPaths[6];
        fill.clear();below.clear();above.clear();
        const float target=processor.value(adil::loudnessTarget);
        bool open=false;float previousX=0,previousY=0,previousDb=-160;
        for(const auto& c:columns)
        {
            if(!c.valid){if(open){fill.lineTo(previousX,graph.getBottom());fill.closeSubPath();}open=false;continue;}
            const float xx=graph.getX()+c.x, yy=y(c.loudnessDb);
            if(!open){fill.startNewSubPath(xx,graph.getBottom());fill.lineTo(xx,yy);open=true;}
            else
            {
                fill.lineTo(xx,yy);
                if((previousDb>target)==(c.loudnessDb>target))
                {
                    auto& line=c.loudnessDb>target?above:below;
                    line.startNewSubPath(previousX,previousY);line.lineTo(xx,yy);
                }
                else
                {
                    const auto fraction=(target-previousDb)/(c.loudnessDb-previousDb);
                    const auto crossX=previousX+fraction*(xx-previousX), crossY=y(target);
                    auto& before=previousDb>target?above:below;auto& after=c.loudnessDb>target?above:below;
                    before.startNewSubPath(previousX,previousY);before.lineTo(crossX,crossY);
                    after.startNewSubPath(crossX,crossY);after.lineTo(xx,yy);
                }
            }
            previousX=xx;previousY=yy;previousDb=c.loudnessDb;
        }
        if(open){fill.lineTo(previousX,graph.getBottom());fill.closeSubPath();}
        g.setColour(background.withAlpha(.12f));g.fillPath(fill);
        g.setColour(loudGreen);g.strokePath(below,juce::PathStrokeType(1.6f));
        g.setColour(loudYellow);g.strokePath(above,juce::PathStrokeType(1.6f));
    }
    void mouseDown(const juce::MouseEvent& event) override
    {
        if (channels.withWidth(40).withHeight(16).contains(event.getPosition()))
        {
            processor.resetPeakHold();
            snapshot = processor.meters();
            repaint(channels);
            return;
        }
        if (channels.withTrimmedLeft(40).withHeight(16).contains(event.getPosition()))
        {
            processor.resetGainReductionHold();
            snapshot = processor.meters();
            repaint(channels);
            return;
        }
        if (channels.contains(event.getPosition()) && snapshot.channels > 8)
        {
            channelPage = (channelPage + 1) % ((snapshot.channels + 7) / 8);
            repaint(channels);
        }
    }
    void drawMeters(juce::Graphics& g)
    {
        const int start = channelPage * 8 < snapshot.channels ? channelPage * 8 : 0;
        const int count = juce::jlimit(1,8,snapshot.channels-start);
        auto area=channels;area.removeFromTop(16);area.removeFromBottom(16);
        const int width=juce::jmax(2,(area.getWidth()-18)/count);
        g.setFont(juce::FontOptions(10.f));
        for(int i=0;i<count;++i)
        {
            const int c=start+i;
            auto r=juce::Rectangle<float>(float(area.getX()+i*width),float(area.getY()),float(width-2),float(area.getHeight()));
            g.setColour(background);g.fillRect(r);
            auto level=[&](float db){return r.getY()+adil::display::levelY(db,scale())*r.getHeight();};
            const auto peak=snapshot.outputPeak[c];
            auto yy=level(peak);g.setTiledImageFill(meterRamp,area.getX(),area.getY(),1.f);g.fillRect(r.withTop(yy));
            yy=level(snapshot.rms[c]);g.setColour(foreground.withAlpha(.45f));g.fillRect(r.withWidth(r.getWidth()*.35f).withTop(yy));
            yy=level(snapshot.truePeak[c]);g.setColour(foreground);g.drawHorizontalLine(juce::roundToInt(yy),r.getX(),r.getRight());
            g.setColour(muted);g.drawText(juce::String(c+1),r.withTop(r.getBottom()+1).withHeight(14),juce::Justification::centred);
        }
        auto gr=juce::Rectangle<float>(float(area.getRight()-12),float(area.getY()),10.f,float(area.getHeight()));
        g.setColour(background);g.fillRect(gr);g.setColour(reductionColour);
        g.fillRect(gr.withHeight(adil::display::levelY(-snapshot.gainReduction,scale())*gr.getHeight()));
        const auto grReadout = adil::roundedDisplayValue(-snapshot.heldGainReduction, 1);
        g.drawText(juce::String(grReadout, 1), channels.withTrimmedLeft(40).withHeight(14).toFloat(), juce::Justification::centredRight);
        const float peakReadout = processor.value(adil::truePeakMeter) > .5f ? snapshot.heldTruePeak : snapshot.heldOutputPeak;
        const auto peakState = adil::display::truePeakState(peakReadout, processor.value(adil::output), snapshot.clipping);
        g.setColour(peakState == adil::display::TruePeakState::aboveZero ? reductionColour
                  : peakState == adil::display::TruePeakState::aboveCeiling ? loudYellow : foreground);
        g.drawText(levelText(peakReadout),channels.withWidth(40).withHeight(14).toFloat(),juce::Justification::centredLeft);
    }
    void drawLoudness(juce::Graphics& g)
    {
        const float target=processor.value(adil::loudnessTarget),top=target+(processor.value(adil::loudnessHeadroom)<.5f?9.f:18.f);
        const bool relative = processor.value(adil::loudnessRelative) > .5f;
        auto area=loudArea.withTrimmedTop(26).withTrimmedBottom(114).toFloat();
        if(area.getHeight()>=5.f)
        {
            const auto ly=[&](float v){return area.getY()+juce::jlimit(0.f,1.f,(top-v)/36.f)*area.getHeight();};
            float previousLabel=-100.f;
            g.setFont(juce::FontOptions(10.f));for(int n=0;n<=36;n+=3){float v=top-n,yy=ly(v);g.setColour(raised);g.drawHorizontalLine(juce::roundToInt(yy),area.getX(),area.getRight());if(yy-previousLabel<9.5f) continue;previousLabel=yy;g.setColour(muted);g.drawText(juce::String(v-(relative?target:0),0),juce::Rectangle<float>(area.getRight()-28,yy-7,28,14),juce::Justification::centredRight);}
            float values[]={snapshot.shortTermLUFS,snapshot.momentaryLUFS,snapshot.integratedLUFS};const char* names[]={"S","M","I"};
            for(int i=0;i<3;++i){auto r=juce::Rectangle<float>(area.getX()+8+i*36,ly(values[i]),27,area.getBottom()-ly(values[i]));g.setColour(values[i]>target?loudYellow:loudGreen);g.fillRect(r);g.setColour(muted);g.drawText(names[i],juce::Rectangle<float>(r.getX(),area.getBottom()+1,27,13),juce::Justification::centred);}
            g.setColour(foreground);g.drawHorizontalLine(juce::roundToInt(ly(target)),area.getX(),area.getRight()-30);
        }
        const float current=loudnessValue(snapshot.momentaryLUFS,snapshot.shortTermLUFS,snapshot.integratedLUFS);
        const float displayedCurrent = current > -159.f ? current - (relative ? target : 0.f) : -160.f;
        g.setColour(foreground);
        g.setFont(juce::FontOptions(18.5f));
        g.drawText(levelText(displayedCurrent)+(relative?" LU":" LUFS"),
                   loudArea.withTop(loudArea.getBottom()-75).withHeight(22),juce::Justification::centred);
        g.setFont(juce::FontOptions(9.5f));
        const bool hasRange = snapshot.loudnessRange > 0.0f || snapshot.integratedLUFS > -159.0f || snapshot.maxShortTermLUFS > -159.0f;
        const juce::String lraValue = hasRange ? juce::String(adil::roundedDisplayValue(snapshot.loudnessRange, 1), 1) + " LU" : "--";
        auto lraRow = loudArea.withTop(loudArea.getBottom()-52).withHeight(12).reduced(4, 0);
        g.setColour(muted);
        g.drawText("LRA", lraRow.withWidth(32), juce::Justification::centredLeft);
        g.setColour(foreground);
        g.drawText(lraValue, lraRow.withTrimmedLeft(32), juce::Justification::centredRight);
        const float maxM = snapshot.maxMomentaryLUFS > -159.f ? snapshot.maxMomentaryLUFS - (relative ? target : 0.f) : -160.f;
        const float maxS = snapshot.maxShortTermLUFS > -159.f ? snapshot.maxShortTermLUFS - (relative ? target : 0.f) : -160.f;
        auto maxRow = loudArea.withTop(loudArea.getBottom()-39).withHeight(12).reduced(4, 0);
        auto leftMax = maxRow.removeFromLeft(maxRow.getWidth() / 2);
        g.setColour(muted);
        g.drawText("Max M " + levelText(maxM), leftMax, juce::Justification::centredLeft);
        g.drawText("Max S " + levelText(maxS), maxRow, juce::Justification::centredRight);
    }
    ADILAudioProcessor& processor; adil::MeterSnapshot snapshot;
    adil::display::History history;std::vector<adil::display::Column> columns;std::vector<adil::display::PeakLabel> tags;std::vector<adil::DisplayFrame> frames;
    std::array<juce::Path,8> renderPaths;
    juce::Image gridCache, outputRamp, meterRamp;juce::Rectangle<float> graph;juce::Rectangle<int> channels,loudArea;
    std::array<float,6> paintedSettings {};
    juce::TextButton timeButton{"Short Term"},rangeButton{"+9 LU / Absolute"},targetButton{"Target -14 LUFS"},pauseButton{"||"},clearButton{"R"};
    const juce::Colour reductionColour{reductionRed};
    std::uint64_t lastEpoch=0; bool historyInitialized=false;
    double displayTime=0,lastWall=0; bool moving=false; int paintedScale=-1,paintedMode=-1;
    int previousScale=-1, channelPage=0;double timeOffset=0,lastAudioEnd=0;bool mapped=false;
};

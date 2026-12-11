#include "Editor.h"
#include "../../../Shared/KnobReset.h"
#include "../../../Shared/PeakReadoutReset.h"
#include "../../../Shared/UndoShortcut.h"
#include <algorithm>
#include <cmath>

namespace adig
{
namespace
{
using Tree=juce::AudioProcessorValueTreeState;
using Box=juce::Rectangle<int>;
using Plot=juce::Rectangle<float>;
const juce::Colour windowColour{0xff131316},barColour{0xff1c1c21},panelColour{0xff202027},
    well{0xff141418},edge{0xff3f3f4b},textColour{0xffd9d9de},dim{0xff9696a1},amber{0xffffb13b},
    blue{0xff5ec8ff},green{0xff62d36b},red{0xffff625c},violet{0xffc479ff};
const char* const styleNames[]{"Classic","Clean","Vocal","Guitar","Upward","Ducking"};
void textAt(juce::Graphics& g,const juce::String& s,Box box,float px,juce::Colour ink,
            juce::Justification align=juce::Justification::centredLeft)
{
    g.setColour(ink);g.setFont(juce::FontOptions(px));g.drawText(s,box,align,true);
}
void frame(juce::Graphics& g,Plot box)
{
    g.setColour(well);g.fillRoundedRectangle(box,7.f);g.setColour(edge);g.drawRoundedRectangle(box.reduced(.5f),7.f,1.f);
}
float db(float value){return juce::Decibels::gainToDecibels(value,-72.f);}
float scaleY(Plot plot,float level){return plot.getBottom()-plot.getHeight()*std::clamp((level+72.f)/72.f,0.f,1.f);}
float scaleX(Plot plot,float level){return plot.getX()+plot.getWidth()*std::clamp((level+72.f)/72.f,0.f,1.f);}
juce::String levelText(float level){return level<=-72.f?juce::String("-inf"):juce::String(level,1);}
juce::File library()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("ADI Audio").getChildFile("Presets").getChildFile("ADI-G");
}
}
struct Editor::Theme final : juce::LookAndFeel_V4
{
    Theme()
    {
        setColour(juce::TextButton::buttonColourId,panelColour);setColour(juce::TextButton::buttonOnColourId,amber);
        setColour(juce::TextButton::textColourOffId,textColour);setColour(juce::TextButton::textColourOnId,well);
        setColour(juce::ComboBox::backgroundColourId,panelColour);setColour(juce::ComboBox::outlineColourId,edge);
        setColour(juce::ComboBox::textColourId,textColour);setColour(juce::PopupMenu::backgroundColourId,panelColour);
        setColour(juce::PopupMenu::textColourId,textColour);setColour(juce::ToggleButton::textColourId,textColour);
        setColour(juce::ToggleButton::tickColourId,blue);setColour(juce::Slider::textBoxTextColourId,textColour);
        setColour(juce::Slider::textBoxBackgroundColourId,juce::Colours::transparentBlack);
        setColour(juce::Slider::textBoxOutlineColourId,juce::Colours::transparentBlack);
    }
    void drawRotarySlider(juce::Graphics& g,int x,int y,int w,int h,float progress,
                          float start,float finish,juce::Slider& slider) override
    {
        const float diameter=static_cast<float>(std::max(0,std::min(w,h)-6));
        if(diameter<3.f) return;
        const auto centre=Plot(static_cast<float>(x),static_cast<float>(y),static_cast<float>(w),static_cast<float>(h)).getCentre();
        const auto disk=Plot(diameter,diameter).withCentre(centre);
        const float radius=diameter*.5f-1.f,angle=start+(finish-start)*progress;
        auto arc=[&](float end,juce::Colour ink){
            juce::Path p;p.addCentredArc(centre.x,centre.y,radius,radius,0.f,start,end,true);
            g.setColour(ink);g.strokePath(p,juce::PathStrokeType(std::min(3.f,diameter*.055f),
                juce::PathStrokeType::curved,juce::PathStrokeType::rounded));};
        g.setColour(well);g.fillEllipse(disk);arc(finish,edge);arc(angle,slider.findColour(juce::Slider::rotarySliderFillColourId));
        g.setColour(textColour);
        g.drawLine(centre.x+std::sin(angle)*radius*.53f,centre.y-std::cos(angle)*radius*.53f,
                   centre.x+std::sin(angle)*radius*.80f,centre.y-std::cos(angle)*radius*.80f,2.f);
    }
    juce::Label* createSliderTextBox(juce::Slider& slider) override
    {
        return adi::createCommandResetSliderTextBox(*this, slider);
    }
};
struct Editor::Field final : juce::Component
{
    Field(Tree& state,Control id)
    {
        auto* parameter=state.getParameter(ids[id]);const auto caption=parameter->getName(96);
        label.setText(caption,juce::dontSendNotification);label.setJustificationType(juce::Justification::centred);
        label.setColour(juce::Label::textColourId,dim);label.setFont(juce::FontOptions(11.f));
        if(auto* choices=dynamic_cast<juce::AudioParameterChoice*>(parameter)) {
            menu.addItemList(choices->choices,1);menu.setName(caption);addAndMakeVisible(label);addAndMakeVisible(menu);
            selection=std::make_unique<Tree::ComboBoxAttachment>(state,ids[id],menu);
        } else if(dynamic_cast<juce::AudioParameterBool*>(parameter)!=nullptr) {
            button.setButtonText(caption);button.setName(caption);addAndMakeVisible(button);
            toggle=std::make_unique<Tree::ButtonAttachment>(state,ids[id],button);
        } else {
            knob.setName(caption);knob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            knob.setTextBoxStyle(juce::Slider::TextBoxBelow,false,94,19);
            const auto colour=(id==threshold || id==upwardThreshold)?green:((id==ratio || id==upwardRatio || id==range || id==knee)?amber:
                ((id==keyLevelL || id==keyLevelR || id==keyMixL || id==keyMixR || id==lowPass || id==highPass)?violet:blue));
            knob.setColour(juce::Slider::rotarySliderFillColourId,colour);
            addAndMakeVisible(label);addAndMakeVisible(knob);
            value=std::make_unique<Tree::SliderAttachment>(state,ids[id],knob);
            adi::enableCommandClickReset(knob,*parameter);
            knob.textFromValueFunction=[parameter](double v){return parameter->getText(parameter->convertTo0to1(static_cast<float>(v)),32);};
            knob.valueFromTextFunction=[parameter](const juce::String& s){return double(parameter->convertFrom0to1(parameter->getValueForText(s)));};
            knob.updateText();
        }
    }
    void resized() override
    {
        auto r=getLocalBounds().reduced(1);
        if(toggle) {button.setBounds(r);return;}
        if(selection){label.setBounds(r.removeFromTop(15));menu.setBounds(r.withSizeKeepingCentre(r.getWidth(),std::min(24,r.getHeight())));return;}
        label.setBounds(r.removeFromBottom(16));knob.setBounds(r);
    }
    juce::Label label;
    juce::Slider knob;
    juce::ComboBox menu;
    juce::ToggleButton button;
    std::unique_ptr<Tree::SliderAttachment> value;
    std::unique_ptr<Tree::ComboBoxAttachment> selection;
    std::unique_ptr<Tree::ButtonAttachment> toggle;
};

struct Editor::Graph final : juce::Component
{
    explicit Graph(Editor& owner):ui(owner) {setName("Gate transfer and history");}
    ~Graph() override {endDrag();}
    void resized() override
    {
        auto r=getLocalBounds();
        meterBox=r.removeFromRight(std::clamp(getWidth()/8,104,154));r.removeFromRight(8);
        curveBox=r.removeFromLeft(std::min(r.getHeight(),r.getWidth()/3));r.removeFromLeft(8);timeBox=r;
        auto interior=[](Box b){ b.removeFromTop(32);b.removeFromBottom(22);return b.reduced(12,1).toFloat();};
        transfer=interior(curveBox);timeline=interior(timeBox);dirty=true;
    }
    bool update()
    {
        const std::array<float,8> nextValues{{ui.read(style),ui.read(threshold),ui.read(upwardThreshold),ui.read(ratio),
            ui.read(upwardRatio),ui.read(range),ui.read(knee),ui.read(external)}};
        const unsigned sequence=ui.proc.published.load(std::memory_order_acquire);
        const unsigned count=std::min(sequence-epoch,Processor::columns);
        const bool settled=equalColumns>=Processor::columns;
        if(sequence<epoch)equalColumns=0;
        for(unsigned i=0;i<count;++i) {
            const auto& col=ui.proc.history[(sequence-count+i)%Processor::columns];
            const std::array<float,8> sample{{col.in.load(),col.out.load(),col.inputL.load(),col.inputR.load(),
                col.outputL.load(),col.outputR.load(),col.key.load(),ui.upward?col.gainMax.load():col.gainMin.load()}};
            equalColumns=sample==previousColumn?std::min(Processor::columns,equalColumns+1):1u;previousColumn=sample;
        }
        syncPeaks();
        const bool redraw=dirty || settings!=nextValues || (count>0 && (!settled || equalColumns<Processor::columns));
        dirty|=settings!=nextValues;settings=nextValues;epoch=sequence;
        if(redraw)repaint();return redraw;
    }
    void syncPeaks()
    {
        const unsigned sequence=ui.proc.published.load(std::memory_order_acquire);
        const unsigned count=std::min(sequence-peakSeen,Processor::columns);
        for(unsigned i=0;i<count;++i) {
            const auto& col=ui.proc.history[(sequence-count+i)%Processor::columns];
            peakHold[0]=std::max(peakHold[0],col.inputL.load(std::memory_order_relaxed));
            peakHold[1]=std::max(peakHold[1],col.inputR.load(std::memory_order_relaxed));
            peakHold[2]=std::max(peakHold[2],col.outputL.load(std::memory_order_relaxed));
            peakHold[3]=std::max(peakHold[3],col.outputR.load(std::memory_order_relaxed));
            peakHoldGainMin=std::min(peakHoldGainMin,col.gainMin.load(std::memory_order_relaxed));
            peakHoldGainMax=std::max(peakHoldGainMax,col.gainMax.load(std::memory_order_relaxed));
        }
        peakSeen=sequence;
    }
    std::array<Box,3> meterReadoutRects() const
    {
        auto inner=meterBox.reduced(9,5);
        inner.removeFromTop(22);
        auto numbers=inner.removeFromBottom(20);
        const int column=inner.getWidth()/3;
        return {numbers.removeFromLeft(column),numbers.removeFromLeft(column),numbers};
    }
    float thresholdDb() const{return ui.read(ui.upward?upwardThreshold:threshold);}
    bool hasHysteresis() const {return static_cast<int>(ui.read(style))==0;}
    void drawGrid(juce::Graphics& g,Plot r,bool vertical) const
    {
        g.setColour(edge.withAlpha(.65f));
        for(int d=-60;d<=0;d+=12){
            const float y=scaleY(r,static_cast<float>(d));
            g.drawHorizontalLine(juce::roundToInt(y),r.getX(),r.getRight());
            if(vertical) g.drawVerticalLine(juce::roundToInt(scaleX(r,static_cast<float>(d))),r.getY(),r.getBottom());
        }
    }
    void paint(juce::Graphics& g) override
    {
        syncPeaks();
        frame(g,curveBox.toFloat());frame(g,timeBox.toFloat());frame(g,meterBox.toFloat());
        textAt(g,"TRANSFER",curveBox.reduced(10,4).removeFromTop(20),11.f,dim);
        textAt(g,"HISTORY",timeBox.reduced(10,4).removeFromTop(20),11.f,dim);
        auto legend=timeBox.reduced(12,4).removeFromTop(20);
        for(const auto& item:std::array<std::pair<const char*,juce::Colour>,4>{{{"KEY",violet},{"GR",red},{"OUT",blue},{"IN",dim}}}){
            if(item.first[0]=='K' && (ui.read(external)<.5f || !ui.advanced)) continue;
            textAt(g,item.first,legend.removeFromRight(32),10.f,item.second,juce::Justification::centred);
        }
        if(transfer.isEmpty() || timeline.isEmpty()) return;
        drawGrid(g,transfer,true);drawGrid(g,timeline,false);
        if(dirty){
            curve.clear();closing.clear();
            for(int i=0;i<=144;++i){
                const float level=-72.f+.5f*static_cast<float>(i),x=scaleX(transfer,level);
                const float y1=scaleY(transfer,ui.proc.staticOutputDb(level,false));
                if(i==0) curve.startNewSubPath(x,y1); else curve.lineTo(x,y1);
                if(hasHysteresis()){
                    const float y2=scaleY(transfer,ui.proc.staticOutputDb(level,true));
                    if(i==0) closing.startNewSubPath(x,y2);else closing.lineTo(x,y2);}
            }
            dirty=false;
        }
        g.setColour(edge);g.drawLine(transfer.getX(),transfer.getBottom(),transfer.getRight(),transfer.getY());
        g.setColour(amber.withAlpha(.5f));g.strokePath(closing,juce::PathStrokeType(1.2f));
        g.setColour(amber);g.strokePath(curve,juce::PathStrokeType(2.1f));
        const float thresh=thresholdDb(),pointX=scaleX(transfer,thresh),pointY=scaleY(transfer,ui.proc.staticOutputDb(thresh,true));
        g.setColour(green);g.fillEllipse(pointX-4.f,pointY-4.f,8.f,8.f);
        textAt(g,"IN dB",curveBox.reduced(10,2).removeFromBottom(16),10.f,dim,juce::Justification::centredRight);
        const auto end=ui.proc.published.load(std::memory_order_acquire);
        const auto available=std::min(end,Processor::columns);
        const float dx=timeline.getWidth()/float(Processor::columns-1);
        std::array<juce::Path,4> paths;
        float lastX=timeline.getX();
        for(unsigned i=0;i<available;++i){
            const auto& c=ui.proc.history[(end-available+i)%Processor::columns];
            const float x=timeline.getX()+float(Processor::columns-available+i)*dx;
            const float gain=ui.upward?c.gainMax.load(std::memory_order_relaxed):c.gainMin.load(std::memory_order_relaxed);
            const std::array<float,4> levels{{db(c.in.load(std::memory_order_relaxed)),db(c.out.load(std::memory_order_relaxed)),
                -std::abs(db(gain)),db(c.key.load(std::memory_order_relaxed))}};
            for(std::size_t k=0;k<levels.size();++k){
                const float y=scaleY(timeline,levels[k]);if(i==0) paths[k].startNewSubPath(x,y);else paths[k].lineTo(x,y);}
            lastX=x;
        }
        const float firstX=timeline.getX()+float(Processor::columns-available)*dx;
        if(available>1){
            auto fill=[&](const juce::Path& p,float base,juce::Colour ink){auto shape=p;shape.lineTo(lastX,base);shape.lineTo(firstX,base);
                shape.closeSubPath();g.setColour(ink);g.fillPath(shape);};
            fill(paths[0],timeline.getBottom(),textColour.withAlpha(.24f));
            fill(paths[1],timeline.getBottom(),blue.withAlpha(.17f));g.setColour(blue);g.strokePath(paths[1],juce::PathStrokeType(1.5f));
            fill(paths[2],timeline.getY(),red.withAlpha(.23f));g.setColour(red);g.strokePath(paths[2],juce::PathStrokeType(1.2f));
            if(ui.advanced && ui.read(external)>.5f){g.setColour(violet);g.strokePath(paths[3],juce::PathStrokeType(1.25f));}
        }
        auto horizontal=[&](float lev,juce::Colour ink){const float y=scaleY(timeline,lev);g.setColour(ink);g.drawLine(timeline.getX(),y,timeline.getRight(),y,1.f);};
        horizontal(thresh,green.withAlpha(.85f));if(hasHysteresis()) horizontal(thresh-7.f,green.withAlpha(.35f));
        textAt(g,"-6 s",timeBox.reduced(12,2).removeFromBottom(16),10.f,dim);
        textAt(g,"Now",timeBox.reduced(12,2).removeFromBottom(16),10.f,dim,juce::Justification::centredRight);
        drawMeters(g,end);
    }
    void drawMeters(juce::Graphics& g,unsigned end) const
    {
        auto inner=meterBox.reduced(9,5);auto captions=inner.removeFromTop(22);inner.removeFromBottom(20);
        const auto readouts=meterReadoutRects();
        const int column=inner.getWidth()/3;
        std::array<float,5> levels{{-72,-72,-72,-72,0}};
        if(end>0){
            const auto& c=ui.proc.history[(end-1)%Processor::columns];
            levels={{db(c.inputL.load()),db(c.inputR.load()),db(c.outputL.load()),db(c.outputR.load()),
                db(ui.upward?c.gainMax.load():c.gainMin.load())}};
        }
        const float heldGr=db(ui.upward?peakHoldGainMax:peakHoldGainMin);
        for(int i=0;i<3;++i){
            const auto tint=i==0?green:(i==1?blue:red);
            textAt(g,i==0?"IN":i==1?"OUT":"GR",captions.removeFromLeft(column),11.f,tint,juce::Justification::centred);
            const auto area=inner.removeFromLeft(column).reduced(2,3);
            const auto meter=[&](Box b,float level,float held,bool reduction){
                g.setColour(panelColour);g.fillRect(b);auto ink=b.toFloat();
                const auto amount=std::clamp(reduction?std::abs(level)/72.f:(level+72.f)/72.f,0.f,1.f);
                auto bar=reduction?ink.removeFromTop(ink.getHeight()*amount):ink.removeFromBottom(ink.getHeight()*amount);
                g.setColour(tint);g.fillRect(bar);
                const bool showHold=reduction?std::abs(held)>0.05f:held>-72.f;
                if(showHold){
                    const auto holdAmt=std::clamp(reduction?std::abs(held)/72.f:(held+72.f)/72.f,0.f,1.f);
                    const float holdY=reduction?b.toFloat().getY()+b.toFloat().getHeight()*holdAmt
                                               :b.toFloat().getBottom()-b.toFloat().getHeight()*holdAmt;
                    g.setColour(textColour);g.drawHorizontalLine(juce::roundToInt(holdY),b.toFloat().getX(),b.toFloat().getRight());
                }
            };
            const auto index=static_cast<std::size_t>(2*i);
            if(i==2) meter(area,levels[index],heldGr,true);
            else {auto bars=area;meter(bars.removeFromLeft(bars.getWidth()/2).reduced(1,0),levels[index],db(peakHold[index]),false);
                meter(bars.reduced(1,0),levels[index+1],db(peakHold[index+1]),false);}
            const float shown=i==2?heldGr:db(std::max(peakHold[index],peakHold[index+1]));
            textAt(g,levelText(shown),readouts[static_cast<std::size_t>(i)],10.f,textColour,juce::Justification::centred);
        }
    }
    void mouseDown(const juce::MouseEvent& e) override
    {
        endDrag();
        const auto zones=meterReadoutRects();
        if(adi::handlePeakReadoutClick(
               e,
               adi::peakReadoutZone(zones[0],[this]{
                   peakHold[0]=peakHold[1]=0.f;
                   peakSeen=ui.proc.published.load(std::memory_order_acquire);
                   repaint();
               }),
               adi::peakReadoutZone(zones[1],[this]{
                   peakHold[2]=peakHold[3]=0.f;
                   peakSeen=ui.proc.published.load(std::memory_order_acquire);
                   repaint();
               }),
               adi::peakReadoutZone(zones[2],[this]{
                   peakHoldGainMin=peakHoldGainMax=1.f;
                   peakSeen=ui.proc.published.load(std::memory_order_acquire);
                   repaint();
               })))
            return;
        const auto point=e.position;
        const float t=thresholdDb();
        const float nodeX=scaleX(transfer,t),nodeY=scaleY(transfer,ui.proc.staticOutputDb(t,true));
        const bool handle=juce::Point<float>(nodeX,nodeY).getDistanceFrom(point)<=12.f;
        const bool onLine=timeline.contains(point) && std::abs(point.y-scaleY(timeline,t))<=9.f;
        if(!handle && !onLine) return;
        fromCurve=handle;gesture=ui.proc.state.getParameter(ids[ui.upward?upwardThreshold:threshold]);
        ui.proc.undo.beginNewTransaction("Threshold");gesture->beginChangeGesture();
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if(!gesture) return;
        const float fraction=fromCurve?(e.position.x-transfer.getX())/transfer.getWidth():(timeline.getBottom()-e.position.y)/timeline.getHeight();
        const auto& limits=gesture->getNormalisableRange();
        const float value=std::clamp(-72.f+72.f*fraction,limits.start,limits.end);
        gesture->setValueNotifyingHost(gesture->convertTo0to1(value));update();
    }
    void mouseUp(const juce::MouseEvent&) override {endDrag();}
    void endDrag(){if(gesture){gesture->endChangeGesture();gesture=nullptr;}}
    Editor& ui;
    Box curveBox,timeBox,meterBox;
    Plot transfer,timeline;
    juce::Path curve,closing;
    std::array<float,8> settings{};
    bool dirty=true,fromCurve=false;
    unsigned epoch=0,equalColumns=0,peakSeen=0;
    std::array<float,8> previousColumn{};
    std::array<float,4> peakHold{};
    float peakHoldGainMin=1.f,peakHoldGainMax=1.f;
    juce::RangedAudioParameter* gesture=nullptr;
};

struct Editor::KeyFilter final : juce::Component
{
    explicit KeyFilter(Editor& owner):ui(owner){setName("Key filter response");}
    ~KeyFilter() override {endDrag();}
    void resized() override {dirty=true;}
    void update()
    {
        const std::array<double,4> next{{ui.proc.getSampleRate(),ui.read(quality),ui.read(highPass),ui.read(lowPass)}};
        if(dirty || next!=parameters || ui.advanced!=enabledBefore){
            parameters=next;enabledBefore=ui.advanced;dirty=true;repaint();}
    }
    Plot area() const {return getLocalBounds().withTrimmedTop(16).reduced(5,3).toFloat();}
    float xAt(float value) const
    {
        const auto r=area();
        return r.getX()+r.getWidth()*std::clamp(std::log(std::max(5.f,value)/5.f)/std::log(6000.f),0.f,1.f);
    }
    void paint(juce::Graphics& g) override
    {
        const auto r=area();if(r.isEmpty()) return;
        textAt(g,"KEY FILTER",getLocalBounds().removeFromTop(16),10.f,dim);
        frame(g,r);const double rate=parameters[0]*std::pow(2.,parameters[1]);
        if(rate<=0) return;
        if(dirty){
            path.clear();
            const double pi=juce::MathConstants<double>::pi;
            const auto warped=[rate,pi](double hz){return std::tan(pi*std::min(.49,hz/rate));};
            const double high=warped(parameters[2]),low=warped(parameters[3]);
            for(int i=0;i<=120;++i){
                const double t=static_cast<double>(i)/120.,frequency=5.*std::pow(6000.,t);
                if(frequency>=.5*rate)break;
                const double f=warped(frequency);
                // Four identical second-order sections in each enabled key filter.
                double attenuation=0;
                if(enabledBefore && parameters[2]>5) attenuation+=40.*std::log10(1.+std::pow(high/f,4.));
                if(enabledBefore && parameters[3]<30000) attenuation+=40.*std::log10(1.+std::pow(f/low,4.));
                const float x=r.getX()+static_cast<float>(t)*r.getWidth();
                const float y=r.getY()+3.f+(r.getHeight()-7.f)*static_cast<float>(std::min(48.,attenuation)/48.);
                if(!i)path.startNewSubPath(x,y);else path.lineTo(x,y);
            }
            dirty=false;
        }
        g.setColour(enabledBefore?violet:dim);g.strokePath(path,juce::PathStrokeType(1.5f));
        if(enabledBefore){
            for(auto id:{highPass,lowPass}){
                const float x=xAt(ui.read(id));g.setColour(id==highPass?amber:blue);
                g.fillEllipse(x-3.5f,r.getCentreY()-3.5f,7.f,7.f);}
        }
    }
    void mouseDown(const juce::MouseEvent& e) override
    {
        endDrag();if(!ui.advanced || !area().contains(e.position))return;
        const float x=e.position.x;const auto id=std::abs(x-xAt(ui.read(highPass)))<=std::abs(x-xAt(ui.read(lowPass)))?highPass:lowPass;
        gesture=ui.proc.state.getParameter(ids[id]);ui.proc.undo.beginNewTransaction(gesture->getName(80));gesture->beginChangeGesture();mouseDrag(e);
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if(!gesture)return;
        const auto r=area();if(r.getWidth()<=0)return;const auto t=std::clamp((e.position.x-r.getX())/r.getWidth(),0.f,1.f);
        const float frequency=5.f*std::pow(6000.f,t);
        gesture->setValueNotifyingHost(gesture->convertTo0to1(frequency));update();
    }
    void mouseUp(const juce::MouseEvent&) override {endDrag();}
    void endDrag(){if(gesture){gesture->endChangeGesture();gesture=nullptr;}}
    Editor& ui;
    juce::Path path;
    std::array<double,4> parameters{};
    bool dirty=true,enabledBefore=false;
    juce::RangedAudioParameter* gesture=nullptr;
};


Editor::Editor(Processor& p):AudioProcessorEditor(p),proc(p),theme(std::make_unique<Theme>()),graph(std::make_unique<Graph>(*this)),keyFilter(std::make_unique<KeyFilter>(*this))
{
    setLookAndFeel(theme.get());setOpaque(true);setWantsKeyboardFocus(true);
    for(int i=0;i<controlCount;++i){
        const auto index=static_cast<std::size_t>(i);fields[index]=std::make_unique<Field>(p.state,static_cast<Control>(i));
        addChildComponent(*fields[index]);fields[index]->addMouseListener(this,true);
    }
    for(auto* action:{&previous,&next,&save,&slotA,&slotB,&copy,&undoButton,&redoButton,&options,&sideFold}) addAndMakeVisible(*action);
    for(std::size_t i=0;i<styleButtons.size();++i) {
        auto& b=styleButtons[i];b.setButtonText(styleNames[i]);b.setName(juce::String("Style ")+styleNames[i]);
        b.onClick=[this,i]{
            if(selectingMidiTarget){selectingMidiTarget=false;proc.armMidiLearn(style);statusMessage="Move a MIDI controller for Style";repaint(footerBounds);}
            write(style,static_cast<float>(i));timerCallback();};addAndMakeVisible(b);
    }
    addAndMakeVisible(*keyFilter);addAndMakeVisible(presets);presets.setName("Gate preset");addAndMakeVisible(*graph);
    updateSlots();
    previous.setName("Previous preset");next.setName("Next preset");
    previous.onClick=[this]{const int n=presetFiles.size()+1;choosePreset(1+(std::max(1,presets.getSelectedId())-2+n)%n);};
    next.onClick=[this]{const int n=presetFiles.size()+1;choosePreset(1+std::max(1,presets.getSelectedId())%n);};
    save.onClick=[this]{browsePreset(true);};presets.onChange=[this]{choosePreset(presets.getSelectedId());};
    slotA.onClick=[this]{chooseSlot(0);};slotB.onClick=[this]{chooseSlot(1);};
    copy.onClick=[this]{proc.copyComparisonSlot();};
    undoButton.onClick=[this]{graph->endDrag();keyFilter->endDrag();proc.state.copyState();proc.undo.undo();timerCallback();};
    redoButton.onClick=[this]{graph->endDrag();keyFilter->endDrag();proc.state.copyState();proc.undo.redo();timerCallback();};
    options.onClick=[this]{showOptions();};
    sideFold.onClick=[this]{keyFilter->endDrag();sideOpen=!sideOpen;resized();repaint();};refreshPresets();
    setResizable(true,true);setResizeLimits(960,600,1920,1200);setSize(1280,800);timerCallback();startTimerHz(25);
}
Editor::~Editor()
{
    stopTimer();graph->endDrag();keyFilter->endDrag();proc.watchMeters.store(false);
    proc.cancelMidiLearn();
    proc.saveEditedMidiMappings();
    for(auto& f:fields)f->removeMouseListener(this);
    setLookAndFeel(nullptr);
}
void Editor::visibilityChanged(){if(!isShowing()){graph->endDrag();keyFilter->endDrag();proc.watchMeters.store(false);}else timerCallback();}
bool Editor::keyPressed(const juce::KeyPress& key)
{
    return adi::handleUndoRedoShortcut(
        key,
        [this]{graph->endDrag();keyFilter->endDrag();proc.state.copyState();proc.undo.undo();timerCallback();},
        [this]{graph->endDrag();keyFilter->endDrag();proc.state.copyState();proc.undo.redo();timerCallback();});
}
float Editor::read(Control id) const{return proc.state.getRawParameterValue(ids[id])->load(std::memory_order_relaxed);}
void Editor::write(Control id,float physical)
{
    auto* p=proc.state.getParameter(ids[id]);const float normalized=p->convertTo0to1(physical);
    if(normalized==p->getValue())return;
    proc.undo.beginNewTransaction(p->getName(96));p->beginChangeGesture();p->setValueNotifyingHost(normalized);p->endChangeGesture();
}
void Editor::updateSlots()
{
    const int active=proc.activeComparisonSlot();
    slotA.setToggleState(active==0,juce::dontSendNotification);slotB.setToggleState(active==1,juce::dontSendNotification);
    copy.setButtonText(active==0?"Copy A to B":"Copy B to A");
}
void Editor::chooseSlot(int target)
{
    graph->endDrag();keyFilter->endDrag();
    proc.selectComparisonSlot(target);
    updateSlots();timerCallback();
}
void Editor::refreshPresets(const juce::File& selected)
{
    presetFiles=library().findChildFiles(juce::File::findFiles,false,"*.adig");presetFiles.sort();
    presets.clear(juce::dontSendNotification);presets.addItem("Default",1);int current=1;
    for(int i=0;i<presetFiles.size();++i){
        auto& f=presetFiles.getReference(i);presets.addItem(f.getFileNameWithoutExtension(),2+i);if(f==selected) current=2+i;
    }
    presets.addSeparator();presets.addItem("Open preset file...",100000);
    presets.setSelectedId(current,juce::dontSendNotification);
    if(selected!=juce::File() && current==1) presets.setText(selected.getFileNameWithoutExtension(),juce::dontSendNotification);
}
void Editor::choosePreset(int index)
{
    if(index==100000){browsePreset(false);return;}
    if(index==1){
        proc.undo.beginNewTransaction("Default preset");
        for(auto* p:proc.getParameters()) if(p->getValue()!=p->getDefaultValue()){
            p->beginChangeGesture();p->setValueNotifyingHost(p->getDefaultValue());p->endChangeGesture();}
    } else if(index>=2 && index<=1+presetFiles.size()){
        juce::MemoryBlock data;const auto file=presetFiles[index-2];
        if(file.getSize()>262144 || !file.loadFileAsData(data) || !proc.restoreState(data.getData(),static_cast<int>(data.getSize()))){
            statusMessage="Could not load "+file.getFileName();repaint(footerBounds);return;}
    } else return;
    statusMessage.clear();presets.setSelectedId(index,juce::dontSendNotification);timerCallback();repaint(footerBounds);
}
void Editor::browsePreset(bool saving)
{
    const auto folder=library();if(saving && folder.createDirectory().failed()){
        statusMessage="Could not create preset folder";repaint(footerBounds);return;}
    chooser=std::make_unique<juce::FileChooser>(saving?"Save gate preset":"Open gate preset",folder,"*.adig");
    const auto safe=juce::Component::SafePointer<Editor>(this);
    const int flags=saving?(juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::warnAboutOverwriting):juce::FileBrowserComponent::openMode;
    chooser->launchAsync(flags|juce::FileBrowserComponent::canSelectFiles,[safe,saving](const juce::FileChooser& dialog){
        if(!safe)return;auto file=dialog.getResult();if(file==juce::File())return;
        juce::MemoryBlock data;bool ok=false;
        if(saving){file=file.withFileExtension("adig");safe->proc.getStateInformation(data);ok=file.replaceWithData(data.getData(),data.getSize());}
        else ok=file.getSize()<=262144 && file.loadFileAsData(data) && safe->proc.restoreState(data.getData(),static_cast<int>(data.getSize()));
        safe->statusMessage=ok?juce::String():(saving?"Could not save ":"Could not load ")+file.getFileName();
        if(ok)safe->refreshPresets(file);safe->timerCallback();safe->repaint(safe->footerBounds);
    });
}
void Editor::mouseDown(const juce::MouseEvent& event)
{
    if(!selectingMidiTarget)return;
    int index=-1;
    for(int i=0;i<controlCount;++i)
    {
        auto* f=fields[static_cast<std::size_t>(i)].get();
        if(i!=midi && i!=display && i!=bypass && (f==event.originalComponent || f->isParentOf(event.originalComponent)))
            {index=i;break;}
    }
    if(index<0)return;
    selectingMidiTarget=false;proc.armMidiLearn(index);
    statusMessage="Move a MIDI controller for "+proc.state.getParameter(ids[index])->getName(50);
    repaint(footerBounds);
}
void Editor::showOptions()
{
    juce::PopupMenu menu;const std::array<Control,6> choices{{expert,display,aheadOn,external,listen,midSide}};
    for(std::size_t i=0;i<choices.size();++i){
        const auto id=choices[i];menu.addItem(static_cast<int>(i)+1,proc.state.getParameter(ids[id])->getName(80),i<3 || advanced,read(id)>.5f);}
    menu.addSeparator();menu.addItem(7,"Enable MIDI",true,read(midi)>.5f);
    const bool learning=selectingMidiTarget || proc.pendingMidiLearn()>=0;
    menu.addItem(8,learning?"Cancel MIDI Learn":"Learn MIDI controller...",read(midi)>.5f);
    juce::PopupMenu remove;
    bool mapped=false;
    for(int i=0;i<controlCount;++i)
    {
        const int cc=proc.midiControllerFor(i);
        if(cc<0)continue;
        mapped=true;remove.addItem(100+i,proc.state.getParameter(ids[i])->getName(64)+" (CC "+juce::String(cc)+")");
    }
    menu.addSubMenu("Remove MIDI mapping",remove,mapped);menu.addItem(9,"Clear all MIDI mappings",mapped);
    menu.addItem(10,"Save current MIDI mapping");menu.addItem(11,"Revert MIDI mapping");
    const auto safe=juce::Component::SafePointer<Editor>(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&options),[safe,choices,learning](int selection){
        if(!safe || selection<1) return;
        if(selection>=100 && selection<100+controlCount){safe->proc.clearMidiMapping(selection-100);return;}
        if(selection==9){safe->proc.clearMidiMappings();return;}
        if(selection==10 || selection==11)
        {
            if(selection==10)safe->statusMessage=safe->proc.saveMidiMappings()?"MIDI mapping saved":"Could not save the MIDI mapping";
            else safe->statusMessage=safe->proc.revertMidiMappings()?"MIDI mapping restored":"Could not read the saved MIDI mapping";
            safe->repaint(safe->footerBounds);return;
        }
        if(selection==8)
        {
            safe->selectingMidiTarget=!learning;safe->proc.cancelMidiLearn();
            safe->statusMessage=learning?"":"Touch a control, then move a MIDI controller";
            safe->repaint(safe->footerBounds);return;
        }
        if(selection>7)return;
        if(selection==7){safe->proc.cancelMidiLearn();safe->selectingMidiTarget=false;safe->statusMessage.clear();}
        const auto id=selection==7?midi:choices[static_cast<std::size_t>(selection-1)];
        safe->write(id,safe->read(id)>.5f?0.f:1.f);safe->timerCallback();
    });
}

void Editor::resized()
{
    for(auto& f:fields) if(f) f->setVisible(false);
    auto place=[this](Control id,Box area){fields[id]->setBounds(area);fields[id]->setVisible(true);};
    auto strip=[&](Box area,std::initializer_list<Control> items){
        auto count=static_cast<int>(items.size());
        for(auto id:items){place(id,area.removeFromLeft(area.getWidth()/count).reduced(1));--count;}
    };
    auto area=getLocalBounds();auto header=area.removeFromTop(39).reduced(9,5);
    place(bypass,header.removeFromLeft(72));titleBounds=header.removeFromLeft(94);
    previous.setBounds(header.removeFromLeft(24));presets.setBounds(header.removeFromLeft(getWidth()>=1100?187:136));
    next.setBounds(header.removeFromLeft(24));header.removeFromLeft(6);save.setBounds(header.removeFromLeft(49));
    header.removeFromLeft(9);slotA.setBounds(header.removeFromLeft(30));slotB.setBounds(header.removeFromLeft(30));
    copy.setBounds(header.removeFromLeft(86).reduced(3,0));header.removeFromLeft(4);
    undoButton.setBounds(header.removeFromLeft(48));redoButton.setBounds(header.removeFromLeft(48));
    options.setBounds(header.removeFromRight(79));
    auto styles=area.removeFromTop(38).reduced(12,5);stylesLabel=styles.removeFromLeft(47);
    const auto buttonWidth=getWidth()>=1100?89:73;
    for(auto& b:styleButtons)b.setBounds(styles.removeFromLeft(buttonWidth).reduced(1,0));
    footerBounds=area.removeFromBottom(25);area=area.reduced(10,4);
    const int sideH=sideOpen?(advanced?(getHeight()>=710?177:155):94):36;
    sideBounds=area.removeFromBottom(sideH);area.removeFromBottom(7);
    knobsBounds=area.removeFromBottom(getHeight()>=700?152:126);area.removeFromBottom(7);
    bodyBounds=area;if(graph) {graph->setBounds(bodyBounds);graph->setVisible(displayOn);}
    auto knobs=knobsBounds.reduced(7,4);
    const int thresholdWidth=std::clamp(knobs.getWidth()/10,86,134);
    groups[0]=knobs.removeFromLeft(thresholdWidth);
    const int unit=knobs.getWidth()/10;
    groups[1]=knobs.removeFromLeft(3*unit);groups[2]=knobs.removeFromLeft(4*unit);groups[3]=knobs;
    auto contents=[](Box b){b=b.reduced(3,3);b.removeFromTop(16);return b;};
    place(upward?upwardThreshold:threshold,contents(groups[0]).reduced(4,0));
    strip(contents(groups[1]),{upward?upwardRatio:ratio,range,knee});
    auto times=contents(groups[2]);strip(times,{attack,hold,release,ahead});fields[ahead]->setEnabled(read(aheadOn)>.5f);
    strip(contents(groups[3]),{input,output});
    auto side=sideBounds.reduced(9,5);auto controls=side.removeFromTop(25);sideFold.setBounds(controls.removeFromLeft(111));
    place(expert,controls.removeFromLeft(116));place(external,controls.removeFromLeft(112));
    place(listen,controls.removeFromLeft(120));place(aheadOn,controls.removeFromLeft(140));
    place(midi,controls.removeFromLeft(114));fields[midi]->button.setButtonText("Enable MIDI");
    keyFilter->setVisible(sideOpen);
    if(sideOpen){
        place(quality,controls.removeFromRight(85).withHeight(43));controls.removeFromRight(5);
        if(advanced)place(midSide,controls.removeFromLeft(110));
        auto keyBox=side.removeFromLeft(std::clamp(side.getWidth()/5,150,246));
        keyFilter->setBounds(keyBox.reduced(3,1));side.removeFromLeft(5);
        if(advanced){
            auto sideBottom=side.removeFromBottom((side.getHeight()-4)/2);
            strip(side,{highPass,lowPass,keyLevelL,keyMixL,keyLevelR,keyMixR});
            strip(sideBottom,{wet,wetPan,dry,dryPan,inputPan,outputPan});
        } else {auto smallRow=side.withTrimmedRight(std::min(110,side.getWidth()/5));strip(smallRow,{highPass,lowPass,inputPan,outputPan});}
    }
    fields[highPass]->setEnabled(advanced);fields[lowPass]->setEnabled(advanced);fields[external]->setEnabled(advanced);fields[listen]->setEnabled(advanced);
    sideFold.setButtonText(sideOpen?"-  Side chain":"+  Side chain");repaint();
}
void Editor::paint(juce::Graphics& g)
{
    g.fillAll(windowColour);g.setColour(barColour);g.fillRect(0,0,getWidth(),39);g.setColour(edge);g.drawHorizontalLine(38,0.f,float(getWidth()));
    auto title=titleBounds;textAt(g,"ADI-G",title.removeFromLeft(59),17.f,textColour);textAt(g,"Gate",title,11.f,dim);
    textAt(g,"Style",stylesLabel,12.f,dim);frame(g,knobsBounds.toFloat());frame(g,sideBounds.toFloat());
    const char* names[]{"LEVEL","SHAPE","TIMES","INPUT / OUTPUT"};
    for(std::size_t i=0;i<groups.size();++i){
        auto b=groups[i];if(i>0){g.setColour(edge);g.drawVerticalLine(b.getX(),float(b.getY()+8),float(b.getBottom()-8));}
        textAt(g,names[i],b.reduced(8,2).removeFromTop(18),10.f,dim);
    }
    if(!displayOn)textAt(g,"Display off",bodyBounds,14.f,dim,juce::Justification::centred);
    g.setColour(well);g.fillRect(footerBounds);
    const float thresh=read(upward?upwardThreshold:threshold);
    auto footer=footerBounds.reduced(12,1);
    const auto channelText=proc.getMainBusNumOutputChannels()==1?"mono":"stereo";
    const auto sampleRate=proc.getSampleRate();
    const auto rate=(sampleRate>0?juce::String(sampleRate/1000.,sampleRate>=100000?1:2)+" kHz   ":"");
    textAt(g,rate+channelText+"   "+juce::String(proc.getLatencySamples())+" samples",footer.removeFromRight(258),
           11.f,dim,juce::Justification::centredRight);
    juce::String note="Threshold "+juce::String(thresh,1)+" dB";
    if(read(style)<.5f)note+="   Closes "+juce::String(thresh-7.f,1)+" dB";
    const auto end=proc.published.load(std::memory_order_acquire);
    if(displayOn && end>0){
        const auto& c=proc.history[(end-1)%Processor::columns];
        const float gain=db(upward?c.gainMax.load():c.gainMin.load());
        note+="     ";note+=gain<-.05f?"Attenuating":gain>.05f?"Expanding":"Open";note+="   "+juce::String(gain,1)+" dB";
    }
    textAt(g,statusMessage.isEmpty()?note:statusMessage,footer,11.f,textColour);
}
void Editor::timerCallback()
{
    if(!selectingMidiTarget && proc.pendingMidiLearn()<0 && statusMessage.startsWith("Move a MIDI controller"))
        {statusMessage.clear();repaint(footerBounds);}
    const bool newExpert=read(expert)>.5f,newUpward=static_cast<int>(read(style))==4,newDisplay=read(display)>.5f;
    if(newExpert!=advanced || newUpward!=upward || newDisplay!=displayOn){
        graph->endDrag();keyFilter->endDrag();advanced=newExpert;upward=newUpward;displayOn=newDisplay;resized();}
    const int selected=static_cast<int>(read(style));
    for(std::size_t i=0;i<styleButtons.size();++i)styleButtons[i].setToggleState(static_cast<int>(i)==selected,juce::dontSendNotification);
    updateSlots();
    undoButton.setEnabled(proc.undo.canUndo());redoButton.setEnabled(proc.undo.canRedo());fields[ahead]->setEnabled(read(aheadOn)>.5f);
    if(sideOpen && isShowing())keyFilter->update();
    const bool watching=isShowing() && displayOn;proc.watchMeters.store(watching,std::memory_order_relaxed);
    if(!watching) return;
    if(graph->update())repaint(footerBounds);
}
}


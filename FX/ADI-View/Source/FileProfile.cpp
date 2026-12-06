#include "FileProfile.h"
#include "../Analysis/upstream/adi/dsp/spectrum.hpp"
#include <algorithm>
#include <cmath>

namespace adi::view {
double FileProfile::frequency(size_t i) noexcept { return 20.*std::pow(1000.,double(i)/(points-1)); }
ReferenceBins::ReferenceBins(double rate,int n,int binCount)
{
    std::array<int,FileProfile::points> bins {};
    for (size_t i=0;i<FileProfile::points;++i) bins[i]=std::clamp(int(std::lround(FileProfile::frequency(i)*n/rate)),0,binCount-1);
    for (;count<FileProfile::points && FileProfile::frequency(count)<=.5*rate;++count)
    {
        const auto i=count;
        const int lo=i?((bins[i-1]+bins[i]+1)/2):bins[i];
        const int hi=i+1<FileProfile::points?(bins[i]+bins[i+1])/2:bins[i];
        bounds[i]={lo,std::max(lo,hi)+1};
    }

}
bool FileProfile::saveGuide(const juce::File& dest) const
{
    if (!usable()) return false;
    juce::XmlElement root("ViewGuide");
    root.setAttribute("version",1); root.setAttribute("name",dest.getFileNameWithoutExtension());
    for (size_t i=0;i<points;++i)
    {
        auto* bin=root.createNewChildElement("Bin");
        bin->setAttribute("avg",average[i]); bin->setAttribute("low",low[i]); bin->setAttribute("high",high[i]);
    }
    return root.writeTo(dest);
}
FileProfile FileProfile::readGuide(const juce::File& file)
{
    FileProfile p; p.error="Could not read guide";
    if (!file.existsAsFile() || file.getSize()>256*1024) return p;
    auto xml=juce::XmlDocument::parse(file);
    if (!xml || !xml->hasTagName("ViewGuide") || xml->getIntAttribute("version")!=1 || xml->getNumChildElements()!=int(points)) return p;
    size_t n=0;
    for (const auto* e:xml->getChildIterator())
    {
        if (!e->hasTagName("Bin") || !e->hasAttribute("avg") || !e->hasAttribute("low") || !e->hasAttribute("high")) return p;
        auto value=[e](const char* key){return float(e->getDoubleAttribute(key));};
        const auto a=value("avg"),l=value("low"),h=value("high");
        if (!std::isfinite(a) || !std::isfinite(l) || !std::isfinite(h) || l < -201 || h>200 || l>a+.01f || a>h+.01f) return p;
        p.average[n]=a; p.low[n]=l; p.high[n]=h; ++n;
    }
    p.name=xml->getStringAttribute("name",file.getFileNameWithoutExtension()); p.windows=1; p.error.clear(); return p;
}
namespace {
FileProfile analyse(const juce::File& file,const std::atomic<bool>& cancelled,std::atomic<double>& rate,std::atomic<juce::int64>& length)
{
    FileProfile p; p.name=file.getFileNameWithoutExtension();
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (!reader || reader->lengthInSamples<=0 || !reader->numChannels ||
        !std::isfinite(reader->sampleRate) || reader->sampleRate<1000 || reader->sampleRate>768000)
    { p.error="Could not read reference audio"; return p; }
    rate.store(reader->sampleRate); length.store(reader->lengthInSamples); p.sourceFrames=reader->lengthInSamples;
    p.sampleRate=reader->sampleRate; p.seconds=double(reader->lengthInSamples)/p.sampleRate;
    const int n=1<<std::clamp(int(std::lround(std::log2(p.sampleRate*4096./48000.))),5,16);
    adi::dsp::Spectrum fft(n);
    if (!fft.valid()) { p.error="Could not prepare reference analysis"; return p; }
    juce::AudioBuffer<float> block(int(std::min(2u,reader->numChannels)),n);
    std::vector<float> magnitude(fft.bins());
    // Quantiles of time spent at each level. Fixed storage also bounds the
    // cost of analysing a long reference. Sparse/single-level bins retain
    // their exact values at either end of the measured envelope.
    constexpr int intervals=2001;
    constexpr float step=.2f;
    std::vector<std::uint64_t> timeAt(FileProfile::points*intervals);
    std::array<float,FileProfile::points> highest {},lowest {};
    lowest.fill(200.f); highest.fill(-200.f);
    const ReferenceBins mapping(p.sampleRate,n,fft.bins());
    auto db=[](double power){return static_cast<float>(10.*std::log10(std::max(1.e-20,power)));};
    for (juce::int64 first=0;first<reader->lengthInSamples;first+=n)
    {
        if (cancelled.load(std::memory_order_relaxed)) return {};
        const int count=int(std::min<juce::int64>(reader->lengthInSamples-first,n));
        block.clear();
        if (!reader->read(&block,0,count,first,true,true)) { p.error="Reference read interrupted"; return p; }
        std::array<double,FileProfile::points> band {};
        for (int ch=0;ch<block.getNumChannels();++ch)
        {
            auto* samples=block.getWritePointer(ch);
            for (int i=0;i<count;++i) if (!std::isfinite(samples[i])) samples[i]=0;
            fft.analyse({samples,static_cast<size_t>(n)},magnitude);
            for (size_t i=0;i<mapping.count;++i)
            {
                const auto [lo,hi]=mapping.bounds[i];
                auto amplitude=*std::max_element(magnitude.begin()+lo,magnitude.begin()+hi);
                band[i]+=double(amplitude)*amplitude/block.getNumChannels();
            }
        }
        ++p.windows;
        for (size_t i=0;i<p.points;++i)
        {
            const float level=std::clamp(db(band[i]),-200.f,200.f);
            highest[i]=std::max(highest[i],level); lowest[i]=std::min(lowest[i],level);
            const int bucket=std::clamp(static_cast<int>(std::lround((level+200.f)/step)),0,intervals-1);
            timeAt[i*intervals+size_t(bucket)]+=static_cast<std::uint64_t>(count);
        }
    }
    const auto frames=static_cast<std::uint64_t>(reader->lengthInSamples);
    for (size_t i=0;i<p.points;++i)
    {
        const auto quantile=[&](double fraction)
        {
            const auto rank=static_cast<std::uint64_t>(std::ceil(fraction*static_cast<double>(frames)));
            std::uint64_t sum=0;
            for (size_t j=0;j<intervals;++j)
                if ((sum+=timeAt[i*intervals+j])>=rank)
                    return std::clamp(-200.f+float(j)*step,lowest[i],highest[i]);
            return highest[i];
        };
        p.low[i]=quantile(.10); p.average[i]=quantile(.50); p.high[i]=quantile(.95);
    }
    return p;
}
}
ProfileReader::ProfileReader(juce::File file) : thread([this,file=std::move(file)]{
    auto p=file.hasFileExtension("adiguide")?FileProfile::readGuide(file):analyse(file,cancelled,sourceRate,sourceLength);
    if (!cancelled.load()) result.store(std::make_shared<FileProfile>(std::move(p)));
}) {}
ProfileReader::~ProfileReader() { cancelled.store(true); thread.join(); }

int ReferenceBank::selected(const juce::ValueTree& pane)
{
    return juce::jlimit(0, capacity - 1, static_cast<int>(pane.getProperty("referenceSlot", 0)));
}
juce::Identifier ReferenceBank::pathKey(int index)
{
    // The first slot is also the file field stored by earlier projects.
    return index == 0 ? juce::Identifier("referenceFile")
                      : juce::Identifier("referenceFile" + juce::String(index + 1));
}
void ReferenceBank::select(int index, const juce::String& path)
{
    const auto next = static_cast<size_t>(juce::jlimit(0, capacity - 1, index));
    if (next != active) reader.reset();
    active = next;
    auto& entry = entries[active];
    if (!juce::File::isAbsolutePath(path))
    {
        reader.reset();
        entry = {};
        return;
    }
    const juce::File file(path);
    const auto modified = file.getLastModificationTime();
    const auto size = file.getSize();
    if (entry.path != path || entry.modified != modified || entry.size != size)
    {
        reader.reset();
        entry = {path, modified, size, {}};
    }
    if (!entry.profile && !reader) reader = std::make_unique<ProfileReader>(file);
}
bool ReferenceBank::poll()
{
    if (!reader) return false;
    auto result = reader->get();
    if (!result) return false;
    entries[active].profile = std::move(result);
    reader.reset();
    return true;
}
}

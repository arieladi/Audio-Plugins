#include "CombinedScope.h"
#include <iostream>
#include <limits>
#include <random>

using adi::view::TimedAudio;
namespace {
bool testRoundedScopePairs()
{
    using namespace adi::view;
    constexpr std::size_t count=4099; // Include an unaligned scalar tail.
    std::array<float,count> first,second,sum,difference;
    std::array<double,count> totals;
    std::mt19937 random(14113);
    for (std::size_t i=0;i<count;++i) {
        first[i]=std::bit_cast<float>(static_cast<std::uint32_t>(random()));
        second[i]=std::bit_cast<float>(static_cast<std::uint32_t>(random()));
        totals[i]=adiview::finiteScopeValue(first[i]);
    }
    scopePair<true,true>(first,second,sum.data(),difference.data());
    accumulateScope(second,totals.data());
    for (std::size_t i=0;i<count;++i) {
        const double a=std::isfinite(first[i])?static_cast<double>(first[i]):0.;
        const double b=std::isfinite(second[i])?static_cast<double>(second[i]):0.;
        if (std::bit_cast<std::uint32_t>(sum[i])!=std::bit_cast<std::uint32_t>(static_cast<float>(a+b)) ||
            std::bit_cast<std::uint32_t>(difference[i])!=std::bit_cast<std::uint32_t>(static_cast<float>(a-b)) ||
            totals[i]!=a+b) return false;
    }
    return true;
}
bool testNonfiniteLayers()
{
    using namespace adi::view;
    TimedAudio a,b,c;
    const auto nan=std::numeric_limits<float>::quiet_NaN();
    const auto inf=std::numeric_limits<float>::infinity();
    const std::array inputA{1.f,nan,-inf,1.f,.5f},inputB{nan,1.f,inf,.5f,-.5f},inputC{.5f,-inf,1.f,nan,inf};
    AudioStamp stamp; stamp.playing=stamp.hasSongSample=true;
    a.append(48000,stamp,0,{inputA,{}},{}); b.append(48000,stamp,0,{inputB,{}},{}); c.append(48000,stamp,0,{inputC,{}},{});
    const std::array sources{ScopeSource{&b,0},ScopeSource{&c,0}};
    const std::array diff{1.f,-1.f,0.f,.5f,1.f},sumPair{1.f,1.f,0.f,1.5f,0.f},sumAll{1.5f,1.f,1.f,1.5f,0.f};
    for (std::size_t n=1;n<=sources.size();++n) for (int mask:{1,2,3}) {
        bool match=false;
        combineScopeSources(a,std::span(sources).first(n),0,a.end,mask&1,mask&2,[&](auto,auto sum,auto difference){
            const auto& expected=n==1 ? sumPair : sumAll;
            match=(!(mask&1) || std::ranges::equal(sum,expected)) && (!(mask&2) || std::ranges::equal(difference,diff));
        });
        if (!match) return false;
    }
    return true;
}

bool testChannelArithmetic(double hz)
{
    using namespace adi::view;
    using adiview::ScopeChannel;
    TimedAudio a,b,c;
    constexpr int size=1031;
    std::array<float,size> al,ar,bl,br,cl,cr;
    for (int i=0;i<size;++i) {
        al[i]=float(i%7)*.125f; ar[i]=-float((i+3)%9)*.0625f;
        bl[i]=float((i+1)%5)*.25f; br[i]=float(i%11)*.03125f;
        cl[i]=-float(i%13)*.03125f; cr[i]=float(i%3)*.25f;
    }
    AudioStamp st; st.playing=st.hasSongSample=true; st.songSample=-113;
    a.append(hz,st,0,{al,{}},{ar,{}}); b.append(hz,st,0,{bl,{}},{br,{}}); c.append(hz,st,0,{cl,{}},{cr,{}});
    constexpr std::array kinds{ScopeChannel::Stereo,ScopeChannel::Left,ScopeChannel::Right,ScopeChannel::Mid,ScopeChannel::Side,ScopeChannel::MidSide};
    const auto expect=[](ScopeChannel ch,bool right,float l,float r){
        switch (ch) {
            case ScopeChannel::Stereo: return right?r:l;
            case ScopeChannel::Right: return r;
            case ScopeChannel::Mid: return (l+r)*.5f;
            case ScopeChannel::Side: return (l-r)*.5f;
            case ScopeChannel::MidSide: return right?(l-r)*.5f:(l+r)*.5f;
            default: return l;
        }
    };
    for (auto main:kinds) for (auto second:kinds) for (auto third : {ScopeChannel::Stereo,ScopeChannel::Side,ScopeChannel::MidSide}) {
        const std::array sends{ScopeSource{&b,0,second},ScopeSource{&c,0,third}};
        size_t consumed=0;
        bool ok=true;
        combineStereoScopes(a,main,sends,a.begin,a.end,true,true,[&](auto start,auto s,auto sr,auto d,auto dr){
            const bool stereoPair=adiview::scopeIsPair(main) || adiview::scopeIsPair(second);
            ok &= start==a.begin+static_cast<std::int64_t>(consumed) && d.size()==s.size() &&
                  (stereoPair || adiview::scopeIsPair(third))==!sr.empty() && stereoPair==!dr.empty();
            for (size_t i=0;i<s.size();++i) for (bool right:{false,true}) {
                const auto at=consumed+i;
                const auto m=expect(main,right,al[at],ar[at]),k=expect(second,right,bl[at],br[at]),v=expect(third,right,cl[at],cr[at]);
                ok &= (right && !sr.empty()?sr[i]:s[i])==m+k+v && (right && !dr.empty()?dr[i]:d[i])==m-k;
            }
            consumed+=s.size();
        });
        if (!ok || consumed!=size) return false;
    }
    return true;
}

bool testLayerArithmetic(double hz)
{
    using namespace adi::view;
    const int count=static_cast<int>(hz*.65);
    const int delay=17;
    auto sample=[](int index){return static_cast<float>((index%31)-15)*.03125f;};
    auto fill=[&](TimedAudio& dst,int origin,int block,float gain)
    {
        std::vector<float> buffer(block);
        std::uint64_t seq=0;
        for (int pos=0;pos<count;pos+=block)
        {
            const int frames=std::min(block,count-pos);
            for (int i=0;i<frames;++i) buffer[i]=gain*sample(pos+i);
            AudioStamp stamp;
            stamp.playing=stamp.hasSongSample=true; stamp.songSample=origin+pos;
            dst.append(hz,stamp,seq++,{std::span(buffer).first(frames),{}},{});
        }
    };
    TimedAudio master,first,second;
    fill(master,-103,257,1.f); fill(first,-103-delay,64,.25f); fill(second,-103+delay,81,.75f);
    const std::array inputs {ScopeSource{&first,delay},ScopeSource{&second,-delay}};
    for (const auto mask:{0,1,2,3})
    {
        auto next=master.begin;
        bool ok=true;
        combineScopeSources(master,inputs,master.begin,master.end,mask&1,mask&2,
            [&](auto at,auto sum,auto difference)
            {
                ok &= at==next && (!sum.empty())==bool(mask&1) && (!difference.empty())==bool(mask&2);
                for (size_t i=0;i<sum.size();++i)
                    ok &= sum[i]==2.f*sample(int(at)+103+static_cast<int>(i));
                for (size_t i=0;i<difference.size();++i)
                    ok &= difference[i]==.75f*sample(int(at)+103+static_cast<int>(i));
                next+=static_cast<std::int64_t>(std::max(sum.size(),difference.size()));
            });
        if (!ok || next!=(mask?master.end:master.begin)) return false;
    }
    const std::array swapped {inputs[1],inputs[0]};
    bool followsOrder=true;
    combineScopeSources(master,swapped,master.begin,master.end,false,true,
        [&](auto at,auto,auto difference) {
            for (size_t i=0;i<difference.size();++i)
                followsOrder &= difference[i]==.25f*sample(int(at)+103+static_cast<int>(i));
        });
    // A third, unavailable source cannot prevent the first pair's null comparison.
    TimedAudio missing;
    const std::array partial {inputs[0],ScopeSource{&missing,0}};
    std::int64_t last=master.begin;
    combineScopeSources(master,partial,master.begin,master.end,false,true,
        [&](auto at,auto,auto difference){last=at+static_cast<std::int64_t>(difference.size());});
    return followsOrder && last==master.end;
}

bool check(double hz,int offset)
{
    // Negative preroll position, ring wrapping, inverted polarity and
    // unequal callback boundaries exercise the complete alignment contract.
    const auto length=static_cast<int>(hz*.8);
    std::vector<float> dry(length),wet(length),silent(length);
    std::mt19937 rng(7621);
    for (auto& x:dry) x=float(double(rng())/4294967296.-.5);
    for (int i=0;i<length;++i)
        if (i-offset>=0 && i-offset<length) wet[i]=-.7f*dry[i-offset];
    auto stream=[&](TimedAudio& track,const std::vector<float>& x,int block)
    {
        std::uint64_t sequence=0;
        for (int i=0;i<length;i+=block)
        {
            const auto count=static_cast<std::size_t>(std::min(block,length-i));
            adi::view::AudioStamp stamp;
            stamp.playing=stamp.hasSongSample=true; stamp.songSample=i-length/4; stamp.transportEpoch=3;
            track.append(hz,stamp,sequence++,{std::span(x).subspan(i,count),{}},{});
        }
    };
    TimedAudio source, mix, blank;
    stream(source,dry,257); stream(mix,wet,512); stream(blank,silent,512);
    auto measured=adi::view::measureDisplayDelay(mix,source);
    if (measured!=offset || adi::view::measureDisplayDelay(mix,blank)) return false;
    const auto oldGeneration=source.generation;
    adi::view::AudioStamp jump; jump.playing=jump.hasSongSample=true; jump.songSample=-42; jump.transportEpoch=5;
    source.append(hz,jump,0,{std::span(dry).first(81),{}},{});
    return source.begin==-42 && source.end==39 && source.generation!=oldGeneration &&
        source.read(-42,1).left.front()==dry.front() && source.read(39,1).left.empty();
}
}
int main()
{
    if (!testRoundedScopePairs()) { std::cerr<<"scope rounding mismatch\n"; return 1; }
    if (!testNonfiniteLayers()) { std::cerr<<"nonfinite scope inputs\n"; return 1; }
    for (int hz:{44100,48000,88200,96000,176400,192000,352800,384000,705600,768000})
    {
        if (!testChannelArithmetic(hz)) { std::cerr<<"scope channel arithmetic at "<<hz<<'\n'; return 1; }
        if (!testLayerArithmetic(hz)) { std::cerr<<"combined scope at "<<hz<<'\n'; return 1; }
        for (int lag:{-503,0,1,239})
            if (!check(hz,lag)) { std::cerr<<"alignment at "<<hz<<" Hz, lag "<<lag<<'\n'; return 1; }
    }
    std::cout<<"All ten song rates, signed delay, silence, rollover and seek passed\n";
}

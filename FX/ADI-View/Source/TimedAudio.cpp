#include "TimedAudio.h"
#include <pffft.h>
#include <bit>
#include <memory>

namespace adi::view
{
std::optional<int> measureDisplayDelay(const TimedAudio& master,const TimedAudio& send)
{
    if (!master.rate || master.rate!=send.rate || master.songTime!=send.songTime) return {};
    const int limit=static_cast<int>(std::llround(master.rate*.1));
    const auto begin=std::max(master.begin,send.begin), end=std::min(master.end,send.end);
    const int length=static_cast<int>(std::min<std::int64_t>(end-begin,limit*5));
    if (length<limit*3) return {};
    const int size=static_cast<int>(std::bit_ceil(static_cast<unsigned>(length*2)));
    using Buffer=std::unique_ptr<float,decltype(&pffft_aligned_free)>;
    auto allocate=[&]{return Buffer(static_cast<float*>(pffft_aligned_malloc(sizeof(float)*size)),pffft_aligned_free);};
    std::unique_ptr<PFFFT_Setup,decltype(&pffft_destroy_setup)> fft(pffft_new_setup(size,PFFFT_REAL),pffft_destroy_setup);
    auto a=allocate(), b=allocate(), scratch=allocate(), spectrum=allocate();
    if (!fft || !a || !b || !scratch || !spectrum) return {};
    std::fill_n(spectrum.get(),size,0.f);
    double energyA=0,energyB=0;
    for (int ch=0;ch<2;++ch)
    {
        auto fill=[&](const TimedAudio& source,float* dest,double& energy)
        {
            int copied=0;
            double mean=0;
            while (copied<length)
            {
                auto block=source.read(end-length+copied,static_cast<std::size_t>(length-copied));
                auto values=ch==0?block.left:block.right;
                if (values.empty()) return false;
                for (float v:values)
                {
                    dest[copied++]=std::isfinite(v)?v:0.f;
                    mean+=dest[copied-1];
                }
            }
            mean/=length;
            for (int i=0;i<length;++i)
            {
                dest[i]-=static_cast<float>(mean);
                energy+=double(dest[i])*dest[i];
            }
            std::fill(dest+length,dest+size,0.f);
            pffft_transform_ordered(fft.get(),dest,dest,scratch.get(),PFFFT_FORWARD);
            return true;
        };
        if (!fill(master,a.get(),energyA) || !fill(send,b.get(),energyB)) return {};
        spectrum.get()[0]+=a.get()[0]*b.get()[0];
        spectrum.get()[1]+=a.get()[1]*b.get()[1];
        for (int i=2;i<size;i+=2)
        {
            spectrum.get()[i]+=a.get()[i]*b.get()[i]+a.get()[i+1]*b.get()[i+1];
            spectrum.get()[i+1]+=a.get()[i+1]*b.get()[i]-a.get()[i]*b.get()[i+1];
        }
    }
    const double normaliser=std::sqrt(energyA*energyB)*size;
    if (!std::isfinite(normaliser) || normaliser<1.e-15) return {};
    pffft_transform_ordered(fft.get(),spectrum.get(),a.get(),scratch.get(),PFFFT_BACKWARD);
    auto score=[&](int lag){return std::abs(a.get()[lag<0?size+lag:lag])/normaliser;};
    int best=0;
    for (int i=-limit;i<=limit;++i) if (score(i)>score(best)) best=i;
    if (score(best)<.25) return {};
    double other=0;
    for (int i=-limit;i<=limit;++i)
        if (std::abs(i-best)>2) other=std::max(other,score(i));
    // A steady tone can agree at several offsets. Keep the existing trim
    // unless there is one distinct peak.
    if (other>.98*score(best)) return {};
    return best;
}
}

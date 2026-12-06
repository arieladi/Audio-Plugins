#include "../Classic/Smexoscope.h"
#include <iostream>

int main()
{
    for (const int hz:{44100,48000,88200,96000,176400,192000,352800,384000,705600,768000})
    {
        Smexoscope scope;
        scope.prepareToPlay(hz);
        constexpr double spanSeconds=.05;
        const double columnsPerSample=OSC_WIDTH/(spanSeconds*hz);
        scope.setParameter(Smexoscope::kTimeWindow,static_cast<float>((1.5-std::log10(columnsPerSample))/5.));
        const auto frames=static_cast<size_t>(std::llround(hz*.04));
        std::vector<float> l(frames),r(frames);
        const auto impulse=static_cast<size_t>(std::llround(hz*.025));
        l.at(impulse)=.75f;
        for (std::size_t pos=0;pos<l.size();pos+=257)
            scope.process(l.data()+pos,r.data()+pos,static_cast<int>(std::min<std::size_t>(257,l.size()-pos)));
        int index=-1,height=OSC_CENTER;
        for (std::size_t i=0;i<scope.getPeaks().size();++i)
            if (scope.getPeaks()[i].y<height) { index=static_cast<int>(i/2); height=scope.getPeaks()[i].y; }
        if (std::abs(index-OSC_WIDTH*.5)>2 || std::abs(height-OSC_CENTER*.25)>1 || scope.getSampleRate()!=hz)
        { std::cerr<<hz<<" Hz: impulse at "<<index<<" ("<<height<<")\n";return 1; }
        scope.setParameter(Smexoscope::kFreeze,1);
        const auto old=scope.getPeaks();
        scope.process(r.data(),r.data(),static_cast<int>(r.size()));
        if (scope.getPeaks()!=old) return 2;
    }
    std::cout<<"Classic Scope 50 ms ruler, signed amplitude and freeze at ten rates passed\n";
}


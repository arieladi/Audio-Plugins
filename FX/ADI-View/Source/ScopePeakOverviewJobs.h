// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ScopePeakOverview.h"
#include "ScopeBandColours.h"
#include "../Analysis/AtomicSharedPtr.h"
#include <juce_core/juce_core.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>
#include <thread>

namespace adi::view {
// One sleeping display thread per visible editor, created on the first broad
// scope with PCM. Shared panes reuse one set of marks. Replacing a pane's
// window cancels work that no visible source still requests.
class ScopePeakOverviewJobs final {
    struct Job;
public:
    enum class Analysis { Peaks, Colours };
    ScopePeakOverviewJobs() : thread([this]{run();}) {}
    bool takeUpdates() noexcept {return updated.exchange(false,std::memory_order_acq_rel);}
    ~ScopePeakOverviewJobs() {
        {
            std::scoped_lock lock(mutex);
            exit=true;
            if (running) running->cancelled.store(true,std::memory_order_relaxed);
            pending.clear();
        }
        wake.notify_one();
        thread.join();
    }
    using Result=std::shared_ptr<const ScopePeakOverview>;
    Result request(const juce::String& pane,int row,bool partner,const ScopeWaveLayer& layer,
                   const std::vector<adiview::ScopeColumn>& columns) {
        const auto job=subscribe(pane,row,partner,layer,columns,Analysis::Peaks,0.);
        return job ? job->result.load(std::memory_order_acquire) : nullptr;
    }
    using Colours=std::shared_ptr<const ScopeBandPaint>;
    Colours requestColours(const juce::String& pane,int row,bool partner,const ScopeWaveLayer& layer,
                           const std::vector<adiview::ScopeColumn>& columns,double rate) {
        if (!std::isfinite(rate) || rate<=8000.) {clearSlot(pane,row,partner,Analysis::Colours);return {};}
        const auto job=subscribe(pane,row,partner,layer,columns,Analysis::Colours,rate);
        return job ? job->colours.load(std::memory_order_acquire) : nullptr;
    }
private:
    std::shared_ptr<Job> subscribe(const juce::String& pane,int row,bool partner,const ScopeWaveLayer& layer,
                  const std::vector<adiview::ScopeColumn>& columns,Analysis mode,double rate) {
        if (!layer.wave || columns.empty() || columns.size()>512) return {};
        const bool secondProjection=partner && (layer.channel==adiview::ScopeChannel::MidSide ||
            (layer.channel==adiview::ScopeChannel::Stereo && layer.wave->hasStereo()));
        const auto slot=std::make_tuple(pane,row,partner,mode);
        auto& current=slots[slot];
        const auto matches=[&](const auto& candidate) {
            if (!candidate || candidate->mode!=mode || candidate->rate!=rate || candidate->layer.wave!=layer.wave || candidate->layer.channel!=layer.channel ||
                candidate->partner!=secondProjection || candidate->columns.size()!=columns.size()) return false;
            return std::equal(columns.begin(),columns.end(),candidate->columns.begin(),[](const auto& a,const auto& b) {
                return a.firstSample==b.firstSample && a.lastSample==b.lastSample &&
                       a.minimum==b.minimum && a.maximum==b.maximum;
            });
        };
        if (matches(current)) return current;
        auto obsolete=std::move(current);
        for (const auto& entry:slots) {
            if (matches(entry.second)) { current=entry.second; break; }
        }
        if (!current) {
            current=std::make_shared<Job>(layer,columns,secondProjection,mode,rate);
            {
                std::scoped_lock lock(mutex);
                std::erase_if(pending,[](const auto& job){return job->cancelled.load(std::memory_order_relaxed);});
                pending.push_back(current);
            }
            wake.notify_one();
        }
        discard(obsolete);
        return current;
    }
public:
    void clearSlot(const juce::String& pane,int row,bool partner,Analysis mode=Analysis::Peaks) {
        const auto it=slots.find(std::make_tuple(pane,row,partner,mode));
        if (it==slots.end()) return;
        auto obsolete=std::move(it->second);
        slots.erase(it);
        discard(obsolete);
    }
    void clearSource(const juce::String& pane,int row,Analysis mode) {
        clearSlot(pane,row,false,mode);
        clearSlot(pane,row,true,mode);
    }
    void clearSource(const juce::String& pane,int row) {
        clearSource(pane,row,Analysis::Peaks);
        clearSource(pane,row,Analysis::Colours);
    }
    void endPane(const juce::String& pane,int rows) {
        for (auto it=slots.begin();it!=slots.end();) {
            if (std::get<0>(it->first)!=pane || std::get<1>(it->first)<rows) {++it;continue;}
            auto obsolete=std::move(it->second);
            it=slots.erase(it);
            discard(obsolete);
        }
    }
private:
    struct Job {
        Job(ScopeWaveLayer source,const std::vector<adiview::ScopeColumn>& shape,bool second,Analysis kind,double hz)
            : layer(std::move(source)),columns(shape),partner(second),mode(kind),rate(hz) {}
        ScopeWaveLayer layer;
        std::vector<adiview::ScopeColumn> columns;
        bool partner{};
        Analysis mode;
        double rate{};
        adiview::AtomicSharedPtr<const ScopeBandPaint> colours;
        std::atomic<bool> cancelled{};
        adiview::AtomicSharedPtr<const ScopePeakOverview> result;
    };
    void discard(const std::shared_ptr<Job>& job) {
        if (job && std::none_of(slots.begin(),slots.end(),[&](const auto& slot){return slot.second==job;}))
            job->cancelled.store(true,std::memory_order_relaxed);
    }
    void run() {
        for (;;) {
            std::shared_ptr<Job> job;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock,[&]{return exit || !pending.empty();});
                if (exit) return;
                running=pending.front();
                pending.pop_front();
                job=running;
            }
            const auto cancelled=[&]{return job->cancelled.load(std::memory_order_relaxed);};
            if (!cancelled() && job->mode==Analysis::Colours) {
                auto bands=scopeBandColours(job->layer,job->partner,job->rate,job->columns,cancelled);
                if (bands && !cancelled()) {
                    job->colours.store(std::make_shared<ScopeBandPaint>(*bands),std::memory_order_release);
                    updated.store(true,std::memory_order_release);
                }
            } else if (!cancelled()) {
                auto output=scopePeakOverview(job->layer,job->partner,job->columns,cancelled);
                if (output && !cancelled()) {
                    job->result.store(std::move(output),std::memory_order_release);
                    updated.store(true,std::memory_order_release);
                }
            }
            std::scoped_lock lock(mutex);
            running.reset();
        }
    }
    std::atomic<bool> updated{};
    std::map<std::tuple<juce::String,int,bool,Analysis>,std::shared_ptr<Job>> slots;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::shared_ptr<Job>> pending;
    std::shared_ptr<Job> running;
    bool exit{};
    std::thread thread;
};
}

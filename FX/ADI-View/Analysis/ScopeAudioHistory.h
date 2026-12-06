// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace adiview {
class ScopeAudioHistory;

// A picture and its signed PCM can outlive the worker that acquired either.
// Each published window bounds the readable part of its final, append-only page.
class ScopeAudioWindow {
public:
    static constexpr int maximumFrames=960000;
    std::int64_t begin() const noexcept {return first;}
    std::int64_t end() const noexcept {return last;}
    bool hasStereo() const noexcept {return stereo;}
    template<class Visitor>
    bool visit(std::int64_t from,std::int64_t until,Visitor&& consume) const {
        if (from<first || until>last || until<=from) return false;
        while (from<until) {
            const auto offset=static_cast<std::size_t>(from-pageOrigin);
            const auto& page=*pages[offset/pageSize];
            const auto within=offset%pageSize;
            const auto frames=std::min(static_cast<std::size_t>(until-from),pageSize-within);
            const auto left=std::span(page.left).subspan(within,frames);
            const auto right=stereo ? std::span<const float>(*page.right).subspan(within,frames) : left;
            if (!consume(left,right)) return false;
            from+=static_cast<std::int64_t>(frames);
        }
        return true;
    }
private:
    friend class ScopeAudioHistory;
    static constexpr std::size_t pageSize=4096;
    // A new page is filled before any of its samples can reach a reader.
    using Plane=std::array<float,pageSize>;
    struct Page {Plane left;std::unique_ptr<Plane> right;};
    std::vector<std::shared_ptr<const Page>> pages;
    std::int64_t pageOrigin{},first{},last{};
    bool stereo{};
};

// One instance on the display worker per visible source. Seeks and route
// changes start a new page; readers may still safely hold the old pages.
class ScopeAudioHistory {
public:
    explicit ScopeAudioHistory(int retainedFrames) {setLimit(retainedFrames);}
    std::uint64_t generation() const noexcept {return serial;}
    std::int64_t endSample() const noexcept {return last;}
    void setLimit(int frames) {
        const auto requested=std::clamp(frames,1,2*ScopeAudioWindow::maximumFrames);
        if (requested==limit) return;
        limit=requested;
        retained=std::min(limit,retained);
        while (pages.size()>1 && (last-pageOrigin)-retained>=static_cast<std::int64_t>(pageSize)) {
            pages.pop_front();
            pageOrigin+=static_cast<std::int64_t>(pageSize);
        }
    }
    void append(std::int64_t first,std::uint64_t transport,
                std::span<const float> left,std::span<const float> right={}) {
        if (left.empty() || (!right.empty() && right.size()!=left.size()) ||
            left.size()>static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()) ||
            first>std::numeric_limits<std::int64_t>::max()-static_cast<std::int64_t>(left.size())) return;
        if (pages.empty() || transport!=epoch || first!=last || stereo!=!right.empty()) {
            pages.clear();
            serial=nextGeneration.fetch_add(1,std::memory_order_relaxed);
            pageOrigin=last=first;
            epoch=transport;
            stereo=!right.empty();
            retained=0;
        }
        while (!left.empty()) {
            const auto within=static_cast<std::size_t>(last-pageOrigin)%pageSize;
            if (within==0) {
                std::shared_ptr<Page> fresh;
                const auto previousPages=(static_cast<std::size_t>(limit-1)+pageSize-1)/pageSize;
                if (pages.size()>previousPages) {
                    if (pages.front().use_count()==1) fresh=std::move(pages.front());
                    pages.pop_front();
                    pageOrigin+=static_cast<std::int64_t>(pageSize);
                }
                if (!fresh) {
                    fresh=std::make_shared_for_overwrite<Page>();
                    if (stereo) fresh->right=std::make_unique_for_overwrite<ScopeAudioWindow::Plane>();
                }
                pages.push_back(std::move(fresh));
            }
            auto& page=*pages.back();
            const auto frames=std::min(left.size(),pageSize-within);
            std::copy_n(left.data(),frames,page.left.data()+within);
            if (stereo) {
                std::copy_n(right.data(),frames,page.right->data()+within);
                right=right.subspan(frames);
            }
            last+=static_cast<std::int64_t>(frames);
            retained=std::min(limit,retained+static_cast<int>(frames));
            left=left.subspan(frames);
        }
    }
    std::shared_ptr<const ScopeAudioWindow> window(std::int64_t first,std::int64_t end) const {
        if (end>last || first<last-retained || first<pageOrigin || end<=first ||
            end-first>ScopeAudioWindow::maximumFrames) return {};
        const auto initial=static_cast<std::size_t>(first-pageOrigin)/pageSize;
        const auto final=static_cast<std::size_t>(end-1-pageOrigin)/pageSize;
        auto output=std::make_shared<ScopeAudioWindow>();
        output->first=first; output->last=end;
        output->stereo=stereo;
        output->pageOrigin=pageOrigin+static_cast<std::int64_t>(initial*pageSize);
        output->pages.reserve(final-initial+1);
        for (auto i=initial;i<=final;++i) output->pages.push_back(pages[i]);
        return output;
    }
private:
    using Page=ScopeAudioWindow::Page;
    static constexpr auto pageSize=ScopeAudioWindow::pageSize;
    std::deque<std::shared_ptr<Page>> pages;
    int limit{},retained{};
    std::int64_t pageOrigin{},last{};
    inline static std::atomic<std::uint64_t> nextGeneration{1};
    std::uint64_t epoch{},serial{};
    bool stereo{};
};
}

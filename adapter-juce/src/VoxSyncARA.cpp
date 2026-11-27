// SPDX-License-Identifier: AGPL-3.0-or-later
#include "VoxSyncARA.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <set>

namespace
{
const double kMaxShifts[] = { 0.5, 1.0, 1.5, 2.0, 3.0 };
constexpr juce::int64 kArchiveV1 = 0x564F585359303031; // "VOXSY001": first ARA version (one guide, settings, per-clip guide flags)
constexpr juce::int64 kArchiveV2 = 0x564F585359303032; // "VOXSY002": groups

struct Pump : juce::Timer
{
    std::function<void()> fn;
    void timerCallback() override { fn(); }
};

juce::String keyOf (const void* p) { return juce::String::toHexString ((juce::pointer_sized_int) p); }

juce::String analysisSettingsKey (const VoxSettings& s)
{
    return juce::String (s.tightness, 3) + "/" + juce::String (s.maxShift) + "/" + (s.harmony ? "h" : "p");
}

juce::String renderSettingsKey (const VoxSettings& s)
{
    return juce::String (s.strength, 3) + "/" + juce::String (s.protect, 3) + "/" + juce::String (s.engine) + "/" + juce::String (s.sustain, 3) + "/"
           + juce::String (s.harmony ? 0.0 : s.pitch, 3) + "/" + (s.matchLevel ? "L" : "l") + (s.lockEdges ? "E" : "e");
}

std::vector<juce::ARARegionSequence*> sortedSequences (juce::ARADocument& doc)
{
    auto seqs = doc.getRegionSequences();
    std::stable_sort (seqs.begin(), seqs.end(), [] (auto* a, auto* b) { return a->getOrderIndex() < b->getOrderIndex(); });
    return seqs;
}

juce::String trackName (juce::ARARegionSequence* seq, int index)
{
    const char* nm = seq->getName();
    return nm != nullptr && *nm != 0 ? juce::String::fromUTF8 (nm) : "Track " + juce::String (index);
}

void computePeaks (const float* x, std::size_t n, std::vector<float>& out)
{
    const int N = VoxPeaks::kPeaks;
    out.assign ((std::size_t) N * 2, 0.f);
    if (x == nullptr || n == 0) return;
    for (int b = 0; b < N; ++b)
    {
        const auto a = (std::size_t) ((double) b * (double) n / N), e = std::max (a + 1, (std::size_t) ((double) (b + 1) * (double) n / N));
        float lo = 0.f, hi = 0.f;
        for (std::size_t i = a; i < e && i < n; ++i)
            if (std::isfinite (x[i])) { lo = std::min (lo, x[i]); hi = std::max (hi, x[i]); }
        out[(std::size_t) b * 2] = lo;
        out[(std::size_t) b * 2 + 1] = hi;
    }
}

void writeSettings (juce::OutputStream& out, const VoxSettings& s, bool& ok)
{
    ok = out.writeDouble (s.strength) && ok;
    ok = out.writeDouble (s.protect) && ok;
    ok = out.writeDouble (s.tightness) && ok;
    ok = out.writeDouble (s.sustain) && ok;
    ok = out.writeDouble (s.pitch) && ok;
    ok = out.writeInt (s.maxShift) && ok;
    ok = out.writeInt (s.engine) && ok;
    ok = out.writeBool (s.harmony) && ok;
    ok = out.writeBool (s.matchLevel) && ok;
    ok = out.writeBool (s.lockEdges) && ok;
}

VoxSettings readSettings (juce::InputStream& in)
{
    VoxSettings s;
    s.strength = std::clamp (in.readDouble(), 0.0, 1.0);
    s.protect = std::clamp (in.readDouble(), 0.0, 1.0);
    s.tightness = std::clamp (in.readDouble(), 0.0, 1.0);
    s.sustain = std::clamp (in.readDouble(), 0.0, 1.0);
    s.pitch = std::clamp (in.readDouble(), 0.0, 1.0);
    s.maxShift = std::clamp (in.readInt(), 0, 4);
    s.engine = std::clamp (in.readInt(), 0, 2);
    s.harmony = in.readBool();
    s.matchLevel = in.readBool();
    s.lockEdges = in.readBool();
    return s;
}
} // namespace

// ------------------------------------------------------------------------------------------------------------ lifetime
VoxDocumentController::~VoxDocumentController()
{
    pump_.reset();
    cancel_ = true;
    if (worker_.joinable()) worker_.join();
}

juce::ARAAudioModification* VoxDocumentController::doCreateAudioModification (juce::ARAAudioSource* source, ARA::ARAAudioModificationHostRef hostRef,
                                                                              const juce::ARAAudioModification* clone) noexcept
{
    return new VoxAudioModification (source, hostRef, static_cast<const VoxAudioModification*> (clone));
}

juce::ARAPlaybackRenderer* VoxDocumentController::doCreatePlaybackRenderer() noexcept
{
    markDirty();
    return new VoxPlaybackRenderer (getDocumentController());
}

void VoxDocumentController::willBeginEditing (juce::ARADocument*)
{
    editLock_.enterWrite();
    hostEditing_ = true;
}

void VoxDocumentController::didEndEditing (juce::ARADocument*)
{
    hostEditing_ = false;
    editLock_.exitWrite();
    markDirty();
}

void VoxDocumentController::willDestroyAudioSource (juce::ARAAudioSource* source)
{
    {
        const juce::SpinLock::ScopedLockType lk (publishLock_);
        sources_.erase (source);
    }
    auto it = readers_.find (source);
    if (it != readers_.end())
    {
        if (workerRunning_.load()) graveyard_.push_back (std::move (it->second)); // the worker may still hold it; the reader invalidates itself
        readers_.erase (it);
    }
    markDirty();
}

void VoxDocumentController::markDirty (juce::uint32 delayMs)
{
    dirty_ = 1;
    dirtyAt_ = juce::Time::getMillisecondCounter() + delayMs; // let a burst of edits settle
    if (pump_ == nullptr && juce::MessageManager::getInstanceWithoutCreating() != nullptr && juce::MessageManager::getInstance()->isThisTheMessageThread())
    {
        auto p = std::make_unique<Pump>();
        p->fn = [this] { timerCallback(); };
        p->startTimer (150);
        pump_ = std::move (p);
    }
}

void VoxDocumentController::timerCallback()
{
    if (workerRunning_.load()) return;
    if (worker_.joinable()) worker_.join();
    graveyard_.clear();
    if (hostEditing_ || dirty_.load() == 0) return;
    if ((juce::int32) (juce::Time::getMillisecondCounter() - dirtyAt_.load()) < 0) return;
    dirty_ = 0;
    startWorker();
}

// -------------------------------------------------------------------------------------------------------------- tracks
VoxTrackRef VoxDocumentController::refOf (juce::ARARegionSequence* seq)
{
    VoxTrackRef r;
    if (seq == nullptr) return r;
    const char* nm = seq->getName();
    r.name = nm != nullptr ? juce::String::fromUTF8 (nm) : juce::String();
    r.order = seq->getOrderIndex();
    return r;
}

juce::ARARegionSequence* VoxDocumentController::findTrack (const VoxTrackRef& ref)
{
    auto* doc = getDocumentController()->getDocument<juce::ARADocument>();
    if (doc == nullptr) return nullptr;
    juce::ARARegionSequence* byName = nullptr;
    int named = 0;
    for (auto* s : doc->getRegionSequences())
    {
        const char* nm = s->getName();
        if (ref.name.isNotEmpty() && nm != nullptr && juce::String::fromUTF8 (nm) == ref.name) { byName = s; ++named; }
    }
    if (named == 1) return byName;
    for (auto* s : doc->getRegionSequences())
        if (s->getOrderIndex() == ref.order) return s;
    return byName;
}

juce::ARARegionSequence* VoxDocumentController::guideTrackOf (int groupId)
{
    const auto g = group (groupId);
    if (! g.autoGuide)
        if (auto* s = findTrack (g.guide)) return s;
    auto* doc = getDocumentController()->getDocument<juce::ARADocument>();
    if (doc == nullptr) return nullptr;
    for (auto* s : sortedSequences (*doc))
        if (! s->getPlaybackRegions().empty()) return s; // automatic: the top track that has clips
    return nullptr;
}

void VoxDocumentController::setGuideTrack (int groupId, juce::ARARegionSequence* seq)
{
    {
        std::lock_guard<std::mutex> lk (groupsMutex_);
        for (auto& g : groups_)
            if (g.id == groupId) { g.autoGuide = seq == nullptr; g.guide = refOf (seq); }
    }
    markDirty();
}

std::vector<VoxDocumentController::TrackInfo> VoxDocumentController::trackList()
{
    std::vector<TrackInfo> out;
    auto* doc = getDocumentController()->getDocument<juce::ARADocument>();
    if (doc == nullptr) return out;
    int i = 0;
    for (auto* s : sortedSequences (*doc))
    {
        TrackInfo t;
        t.sequence = s;
        t.name = trackName (s, ++i);
        const ARA::ARAColor* c = s->getColor();
        t.colour = c != nullptr ? juce::Colour::fromFloatRGBA (c->r, c->g, c->b, 1.f) : juce::Colours::grey;
        out.push_back (t);
    }
    return out;
}

void VoxDocumentController::migrateLegacyGuide()
{
    if (! legacyPending_) return;
    legacyPending_ = false;
    auto* doc = getDocumentController()->getDocument<juce::ARADocument>();
    if (doc == nullptr) return;
    for (auto* s : sortedSequences (*doc))
        for (auto* pr : s->getPlaybackRegions())
            if (auto* m = pr->getAudioModification<VoxAudioModification>(); m != nullptr && m->legacyGuide)
            {
                std::lock_guard<std::mutex> lk (groupsMutex_);
                groups_.front().autoGuide = false;
                groups_.front().guide = refOf (s);
                return;
            }
}

// -------------------------------------------------------------------------------------------------------------- groups
std::vector<VoxGroup> VoxDocumentController::groups() const
{
    std::lock_guard<std::mutex> lk (groupsMutex_);
    return groups_;
}

VoxGroup VoxDocumentController::group (int id) const
{
    std::lock_guard<std::mutex> lk (groupsMutex_);
    for (const auto& g : groups_) if (g.id == id) return g;
    return groups_.front();
}

int VoxDocumentController::addGroup (const juce::String& name)
{
    std::lock_guard<std::mutex> lk (groupsMutex_);
    VoxGroup g = groups_.front(); // same settings and guide as Main to start with
    g.id = nextGroupId_++;
    g.name = name.isNotEmpty() ? name : "Group " + juce::String (g.id);
    groups_.push_back (g);
    return g.id;
}

void VoxDocumentController::removeGroup (int id)
{
    if (id == 1) return;
    {
        std::lock_guard<std::mutex> lk (groupsMutex_);
        groups_.erase (std::remove_if (groups_.begin(), groups_.end(), [id] (const VoxGroup& g) { return g.id == id; }), groups_.end());
    }
    if (auto* doc = getDocumentController()->getDocument<juce::ARADocument>())
        for (auto* src : doc->getAudioSources())
            for (auto* m : src->getAudioModifications())
                if (auto* vm = static_cast<VoxAudioModification*> (m); vm->groupId == id) vm->groupId = 1;
    markDirty();
}

void VoxDocumentController::updateGroup (const VoxGroup& ng)
{
    {
        std::lock_guard<std::mutex> lk (groupsMutex_);
        for (auto& g : groups_)
            if (g.id == ng.id) g = ng;
    }
    markDirty();
}

int VoxDocumentController::groupOfClip (juce::ARAPlaybackRegion* pr)
{
    auto* m = pr->getAudioModification<VoxAudioModification>();
    const int id = m != nullptr ? m->groupId : 1;
    std::lock_guard<std::mutex> lk (groupsMutex_);
    for (const auto& g : groups_) if (g.id == id) return id;
    return 1; // its group was removed
}

void VoxDocumentController::setClipGroup (juce::ARAPlaybackRegion* pr, int groupId)
{
    auto* doc = getDocumentController()->getDocument<juce::ARADocument>();
    if (doc == nullptr) return;
    for (auto* s : doc->getRegionSequences())
        for (auto* r : s->getPlaybackRegions())
            if (r == pr)
            {
                if (auto* m = pr->getAudioModification<VoxAudioModification>()) m->groupId = groupId;
                markDirty (100);
                return;
            }
}

std::vector<VoxDocumentController::ClipInfo> VoxDocumentController::clips()
{
    std::vector<ClipInfo> out;
    auto* doc = getDocumentController()->getDocument<juce::ARADocument>();
    if (doc == nullptr) return out;
    std::map<int, juce::ARARegionSequence*> guides;
    for (const auto& g : groups()) guides[g.id] = guideTrackOf (g.id);
    const auto tl = trackList();
    for (const auto& t : tl)
        for (auto* pr : t.sequence->getPlaybackRegions())
        {
            ClipInfo c;
            c.region = pr;
            c.track = t.name;
            c.colour = t.colour;
            c.start = pr->getStartInPlaybackTime();
            c.end = pr->getEndInPlaybackTime();
            c.groupId = groupOfClip (pr);
            c.isGuide = guides[c.groupId] == t.sequence;
            {
                std::lock_guard<std::mutex> lk (stateMutex_);
                auto it = states_.find (pr);
                c.state = it == states_.end() ? ClipState::Waiting : it->second.state;
            }
            out.push_back (c);
        }
    return out;
}

std::shared_ptr<const VoxPeaks> VoxDocumentController::peaksFor (const juce::ARAPlaybackRegion* pr)
{
    std::lock_guard<std::mutex> lk (stateMutex_);
    auto it = states_.find (pr);
    return it == states_.end() ? nullptr : it->second.peaks;
}

// -------------------------------------------------------------------------------------------------------------- export
void VoxDocumentController::setExportWav (bool on)
{
    exportWav_ = on;
    if (! on) return;
    {
        // render again (the analysis is kept) so the files are written for what is already aligned
        std::lock_guard<std::mutex> lk (stateMutex_);
        for (auto& [k, st] : states_) st.renderKey = {};
    }
    markDirty (0);
}

juce::File VoxDocumentController::exportFolder() const
{
    return juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("VoxSync Aligned");
}

void VoxDocumentController::realignAll()
{
    {
        std::lock_guard<std::mutex> lk (stateMutex_);
        for (auto& [k, st] : states_) { st.renderKey = {}; st.analysisKey = {}; st.analysis.reset(); }
        lastProblem_ = {};
    }
    markDirty (0);
}

// ------------------------------------------------------------------------------------------------------ audio thread
std::shared_ptr<const VoxSourceAudio> VoxDocumentController::sourceAudio (const void* src)
{
    const juce::SpinLock::ScopedLockType lk (publishLock_);
    auto it = sources_.find (src);
    return it == sources_.end() ? nullptr : it->second;
}

std::shared_ptr<const VoxRegionResult> VoxDocumentController::regionResult (const void* region)
{
    const juce::SpinLock::ScopedLockType lk (publishLock_);
    auto it = results_.find (region);
    return it == results_.end() ? nullptr : it->second;
}

// --------------------------------------------------------------------------------------------------------- the worker
void VoxDocumentController::startWorker()
{
    auto* doc = getDocumentController()->getDocument<juce::ARADocument>();
    if (doc == nullptr) return;
    migrateLegacyGuide();

    std::vector<SourceLoad> loads;
    std::set<const void*> liveSources, liveRegions;
    bool waitingForAccess = false;
    for (auto* src : doc->getAudioSources())
    {
        liveSources.insert (src);
        bool have = false;
        {
            const juce::SpinLock::ScopedLockType lk (publishLock_);
            have = sources_.count (src) != 0;
        }
        if (have) continue;
        if (! src->isSampleAccessEnabled()) { waitingForAccess = true; continue; }
        auto& r = readers_[src];
        if (! r) r = std::make_unique<juce::ARAAudioSourceReader> (src);
        loads.push_back ({ src, r.get(), src->getSampleRate(), (int) src->getChannelCount(), (juce::int64) src->getSampleCount() });
    }

    std::map<int, juce::ARARegionSequence*> guides;
    std::map<int, VoxSettings> settings;
    for (const auto& g : groups()) { guides[g.id] = guideTrackOf (g.id); settings[g.id] = g.settings; }

    std::vector<Task> tasks;
    std::set<const void*> allRegions;
    int index = 0;
    for (auto* seq : sortedSequences (*doc))
    {
        ++index;
        for (auto* pr : seq->getPlaybackRegions())
        {
            allRegions.insert (pr);
            const int gid = groupOfClip (pr);
            auto* guideSeq = guides[gid];
            if (guideSeq == nullptr || guideSeq == seq) continue; // the guide itself plays as recorded
            auto* src = pr->getAudioModification()->getAudioSource();
            Task t;
            t.region = pr;
            t.dubSource = src;
            t.sampleRate = src->getSampleRate();
            t.settings = settings[gid];
            t.trackName = trackName (seq, index);
            const auto range = pr->getSampleRange (t.sampleRate, juce::ARAPlaybackRegion::IncludeHeadAndTail::no);
            t.songStart = range.getStart();
            t.length = range.getLength();
            t.dubStart = pr->getStartInAudioModificationSamples();
            t.analysisKey = keyOf (src) + ":" + juce::String (t.dubStart) + ":" + juce::String (t.songStart) + ":" + juce::String (t.length);
            for (auto* g : guideSeq->getPlaybackRegions())
            {
                auto* gs = g->getAudioModification()->getAudioSource();
                if (std::abs (gs->getSampleRate() - t.sampleRate) > 0.5) continue;
                const auto gr = g->getSampleRange (t.sampleRate, juce::ARAPlaybackRegion::IncludeHeadAndTail::no);
                const auto ov = gr.getIntersectionWith (range);
                if (ov.isEmpty()) continue;
                GuidePiece p { gs, g->getStartInAudioModificationSamples() + (ov.getStart() - gr.getStart()), ov.getStart() - range.getStart(), ov.getLength() };
                t.guide.push_back (p);
                t.analysisKey << "|" << keyOf (gs) << ":" << juce::String (p.srcStart) << ":" << juce::String (p.dstOffset) << ":" << juce::String (p.length);
            }
            t.analysisKey << "#" << analysisSettingsKey (t.settings);
            liveRegions.insert (pr);
            tasks.push_back (std::move (t));
        }
    }

    // forget what no longer exists or is no longer aligned (deleted clips, clips now on a guide track, removed sources)
    {
        const juce::SpinLock::ScopedLockType lk (publishLock_);
        for (auto it = sources_.begin(); it != sources_.end();) it = liveSources.count (it->first) ? std::next (it) : sources_.erase (it);
        for (auto it = results_.begin(); it != results_.end();) it = liveRegions.count (it->first) ? std::next (it) : results_.erase (it);
    }
    {
        std::lock_guard<std::mutex> lk (stateMutex_);
        for (auto it = states_.begin(); it != states_.end();)
        {
            if (liveRegions.count (it->first)) { ++it; continue; }
            if (! allRegions.count (it->first)) { it = states_.erase (it); continue; } // deleted clip
            // the clip still exists but is not aligned right now (it is on a guide track): it will be redone if it becomes a double again
            it->second.renderKey = {};
            it->second.state = ClipState::Waiting;
            ++it;
        }
        for (const auto& t : tasks)
        {
            auto& st = states_[t.region];
            if (st.analysisKey != t.analysisKey || st.renderKey != t.analysisKey + "@" + renderSettingsKey (t.settings)) st.state = ClipState::Waiting;
        }
        lastProblem_ = {};
    }
    if (waitingForAccess) markDirty (2000); // try again shortly

    cancel_ = false;
    workerRunning_ = true;
    progressDone_ = 0;
    progressTotal_ = (int) tasks.size();
    worker_ = std::thread ([this, loads = std::move (loads), tasks = std::move (tasks)]() mutable { runJob (std::move (loads), std::move (tasks)); });
}

void VoxDocumentController::runJob (std::vector<SourceLoad> loads, std::vector<Task> tasks)
{
    bool retry = false;
    // 1. read the audio of every clip source once
    for (const auto& l : loads)
    {
        if (cancel_.load()) break;
        auto audio = std::make_shared<VoxSourceAudio>();
        audio->sampleRate = l.sampleRate;
        const int nch = std::max (1, l.channels);
        audio->channels.assign ((std::size_t) nch, std::vector<float> ((std::size_t) std::max<juce::int64> (0, l.length), 0.f));
        bool ok = l.length > 0;
        constexpr int kChunk = 1 << 16;
        std::vector<float*> ptrs ((std::size_t) nch);
        for (juce::int64 pos = 0; ok && pos < l.length; pos += kChunk)
        {
            if (cancel_.load()) { ok = false; break; }
            const int n = (int) std::min<juce::int64> (kChunk, l.length - pos);
            for (int c = 0; c < nch; ++c) ptrs[(std::size_t) c] = audio->channels[(std::size_t) c].data() + pos;
            ok = l.reader->read (ptrs.data(), nch, pos, n);
        }
        if (! ok) { retry = true; continue; }
        const juce::SpinLock::ScopedLockType lk (publishLock_);
        sources_[l.source] = std::move (audio);
    }

    // 2. align the clips, several at once
    std::atomic<std::size_t> next { 0 };
    std::atomic<bool> anyRetry { false };
    const int threads = std::clamp ((int) std::thread::hardware_concurrency() - 1, 1, 12);
    auto work = [&] {
        for (;;)
        {
            const std::size_t i = next++;
            if (i >= tasks.size() || cancel_.load()) break;
            bool r = false;
            processTask (tasks[i], r);
            if (r) anyRetry = true;
            ++progressDone_;
        }
    };
    std::vector<std::thread> pool;
    for (int k = 1; k < std::min<int> (threads, (int) tasks.size()); ++k) pool.emplace_back (work);
    work();
    for (auto& th : pool) th.join();

    if (retry || anyRetry.load()) { dirtyAt_ = juce::Time::getMillisecondCounter() + 2000; dirty_ = 1; }
    workerRunning_ = false;
}

void VoxDocumentController::processTask (const Task& t, bool& retry)
{
    const juce::String renderKey = t.analysisKey + "@" + renderSettingsKey (t.settings);
    std::shared_ptr<const align::Analysis> prevAnalysis;
    {
        std::lock_guard<std::mutex> lk (stateMutex_);
        auto& st = states_[t.region];
        if (st.renderKey == renderKey && st.state != ClipState::Waiting && st.state != ClipState::Failed) return;
        if (st.analysisKey == t.analysisKey) prevAnalysis = st.analysis;
        st.state = ClipState::Working;
    }
    auto setState = [&] (ClipState cs, std::shared_ptr<const align::Analysis> a, std::shared_ptr<const VoxPeaks> peaks = nullptr, const juce::String& problem = {}) {
        std::lock_guard<std::mutex> lk (stateMutex_);
        auto& st = states_[t.region];
        st.state = cs;
        st.analysisKey = t.analysisKey;
        st.renderKey = cs == ClipState::Waiting || cs == ClipState::Failed ? juce::String() : renderKey;
        st.analysis = std::move (a);
        // keep the last picture while the clip is only waiting to be redone; drop it when the clip can no longer be aligned
        if (peaks != nullptr || cs == ClipState::NoGuide || cs == ClipState::TooShort || cs == ClipState::Failed) st.peaks = std::move (peaks);
        if (problem.isNotEmpty()) lastProblem_ = problem;
    };
    auto drop = [&] {
        const juce::SpinLock::ScopedLockType lk (publishLock_);
        results_.erase (t.region);
    };

    std::shared_ptr<const VoxSourceAudio> dubAudio;
    std::vector<std::shared_ptr<const VoxSourceAudio>> guideAudio;
    {
        const juce::SpinLock::ScopedLockType lk (publishLock_);
        if (auto it = sources_.find (t.dubSource); it != sources_.end()) dubAudio = it->second;
        for (const auto& p : t.guide)
        {
            auto it = sources_.find (p.source);
            guideAudio.push_back (it == sources_.end() ? nullptr : it->second);
        }
    }
    if (! dubAudio || std::any_of (guideAudio.begin(), guideAudio.end(), [] (const auto& g) { return g == nullptr; }))
    {
        retry = true;
        setState (ClipState::Waiting, nullptr);
        return;
    }
    const auto n = (std::size_t) std::max<juce::int64> (0, t.length);
    if (n < (std::size_t) (t.sampleRate * 0.5)) { drop(); setState (ClipState::TooShort, nullptr); return; }

    try
    {
        std::vector<std::vector<float>> dub (dubAudio->channels.size(), std::vector<float> (n, 0.f));
        std::vector<float> dubMono (n, 0.f), guide (n, 0.f);
        for (std::size_t c = 0; c < dub.size(); ++c)
        {
            const auto& src = dubAudio->channels[c];
            for (std::size_t i = 0; i < n; ++i)
            {
                const auto idx = t.dubStart + (juce::int64) i;
                if (idx >= 0 && idx < (juce::int64) src.size()) dub[c][i] = src[(std::size_t) idx];
                dubMono[i] += dub[c][i] / (float) dub.size();
            }
        }
        for (std::size_t k = 0; k < t.guide.size(); ++k)
        {
            const auto& p = t.guide[k];
            const auto& ga = *guideAudio[k];
            const float inv = 1.f / (float) std::max<std::size_t> (1, ga.channels.size());
            for (juce::int64 i = 0; i < p.length; ++i)
            {
                const auto idx = p.srcStart + i, dst = p.dstOffset + i;
                if (idx < 0 || idx >= ga.length() || dst < 0 || dst >= (juce::int64) n) continue;
                float v = 0.f;
                for (const auto& ch : ga.channels) v += ch[(std::size_t) idx];
                guide[(std::size_t) dst] += v * inv;
            }
        }
        double rms = 0;
        for (float v : guide) rms += (double) v * v;
        rms = std::sqrt (rms / (double) n);
        if (rms < 1e-5) { drop(); setState (ClipState::NoGuide, nullptr); return; }

        const auto& s = t.settings;
        auto analysis = prevAnalysis;
        if (! analysis)
        {
            align::AlignSettings as;
            as.tightness = s.tightness;
            as.maxShiftSeconds = kMaxShifts[std::clamp (s.maxShift, 0, 4)];
            const auto an = s.harmony ? align::harmonyAnalysis() : align::AnalysisSettings {};
            analysis = std::make_shared<align::Analysis> (align::analysePair (guide.data(), n, dubMono.data(), n, t.sampleRate, as, an));
        }
        if (cancel_.load()) { setState (ClipState::Waiting, nullptr); return; }
        align::RenderSettings rs;
        rs.engine = s.engine == 1 ? align::Engine::RubberBandR2 : s.engine == 2 ? align::Engine::RubberBandR3 : align::Engine::Signalsmith;
        rs.strength = s.strength;
        rs.protect = s.protect;
        rs.sustain = s.sustain;
        rs.pitchMatch = s.harmony ? 0.0 : s.pitch;
        rs.lockEdges = s.lockEdges;
        auto rr = align::renderAnalysis (dub, *analysis, rs);
        for (auto& c : rr.channels) c.resize (n, 0.f);
        if (rr.channels.empty()) rr.channels.assign (1, std::vector<float> (n, 0.f));
        if (s.matchLevel) align::matchLevels (rr.channels, guide.data(), n, t.sampleRate);

        auto peaks = std::make_shared<VoxPeaks>();
        peaks->seconds = (double) n / t.sampleRate;
        computePeaks (guide.data(), n, peaks->guide);
        computePeaks (dubMono.data(), n, peaks->dub);
        {
            std::vector<float> am (n, 0.f);
            for (const auto& c : rr.channels) for (std::size_t i = 0; i < n; ++i) am[i] += c[i] / (float) rr.channels.size();
            computePeaks (am.data(), n, peaks->aligned);
        }

        juce::String problem = rr.fellBack ? juce::String ("The chosen engine failed on a clip: Signalsmith was used instead.") : juce::String();
        if (exportWav_.load())
        {
            const auto folder = exportFolder();
            folder.createDirectory();
            const double secs = (double) t.songStart / t.sampleRate;
            const int m = (int) (secs / 60.0);
            const auto name = juce::File::createLegalFileName (t.trackName + " - " + juce::String (m) + "m" + juce::String (secs - m * 60.0, 2) + "s aligned.wav");
            const auto file = folder.getChildFile (name);
            file.deleteFile();
            if (auto os = std::make_unique<juce::FileOutputStream> (file); os->openedOk())
            {
                juce::StringPairArray meta;
                meta.set (juce::WavAudioFormat::bwavDescription, "VoxSync: aligned to the guide");
                meta.set (juce::WavAudioFormat::bwavOriginator, "VoxSync");
                meta.set (juce::WavAudioFormat::bwavTimeReference, juce::String (t.songStart)); // where it goes in the song, in samples
                juce::WavAudioFormat wav;
                std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (os.get(), t.sampleRate, (unsigned) rr.channels.size(), 24, meta, 0));
                if (w)
                {
                    os.release();
                    std::vector<const float*> ptr;
                    for (const auto& c : rr.channels) ptr.push_back (c.data());
                    w->writeFromFloatArrays (ptr.data(), (int) ptr.size(), (int) n);
                }
                else problem = "Could not write " + file.getFullPathName();
            }
            else problem = "Could not write " + file.getFullPathName();
        }

        auto res = std::make_shared<VoxRegionResult>();
        res->sampleRate = t.sampleRate;
        res->songStart = t.songStart;
        res->length = (juce::int64) n;
        res->aligned = std::move (rr.channels);
        {
            const juce::SpinLock::ScopedLockType lk (publishLock_);
            results_[t.region] = std::move (res);
        }
        setState (ClipState::Aligned, analysis, peaks, problem);
    }
    catch (const std::exception& e)
    {
        drop();
        setState (ClipState::Failed, nullptr, nullptr, juce::String ("Processing error: ") + e.what());
    }
}

// -------------------------------------------------------------------------------------------------------------- status
juce::String VoxDocumentController::statusText()
{
    const auto cl = clips();
    if (cl.empty()) return "Waiting for clips. Add VoxSync to your lead track and to each double track.";
    std::set<juce::String> tracks;
    for (const auto& c : cl) tracks.insert (c.track);
    if (tracks.size() < 2) return "Only one track uses VoxSync so far. Add it to the lead track and to each double: the top track is the guide.";
    if (busy())
    {
        const int total = progressTotal_.load();
        return total > 0 ? "Aligning... " + juce::String (std::min (progressDone_.load(), total)) + " / " + juce::String (total) + " clips"
                         : juce::String ("Aligning...");
    }
    {
        std::lock_guard<std::mutex> lk (stateMutex_);
        if (lastProblem_.isNotEmpty()) return lastProblem_;
    }
    int aligned = 0, noGuide = 0;
    for (const auto& c : cl) { aligned += c.state == ClipState::Aligned ? 1 : 0; noGuide += c.state == ClipState::NoGuide ? 1 : 0; }
    juce::String s = juce::String (aligned) + (aligned == 1 ? " clip aligned." : " clips aligned.");
    if (noGuide > 0) s << " " << noGuide << " with no guide audio under them.";
    return s + " Edits re-align automatically.";
}

// ------------------------------------------------------------------------------------------------------------- archive
bool VoxDocumentController::doStoreObjectsToStream (juce::ARAOutputStream& out, const juce::ARAStoreObjectsFilter* filter) noexcept
{
    bool ok = true;
    const auto gs = groups();
    ok = out.writeInt64 (kArchiveV2) && ok;
    ok = out.writeBool (alignedOn_.load()) && ok;
    ok = out.writeBool (exportWav_.load()) && ok;
    {
        std::lock_guard<std::mutex> lk (groupsMutex_);
        ok = out.writeInt (nextGroupId_) && ok;
    }
    ok = out.writeInt ((int) gs.size()) && ok;
    for (const auto& g : gs)
    {
        ok = out.writeInt (g.id) && ok;
        ok = out.writeString (g.name) && ok;
        ok = out.writeBool (g.autoGuide) && ok;
        ok = out.writeString (g.guide.name) && ok;
        ok = out.writeInt (g.guide.order) && ok;
        writeSettings (out, g.settings, ok);
    }
    const auto& mods = filter->getAudioModificationsToStore<VoxAudioModification>();
    ok = out.writeInt64 ((juce::int64) mods.size()) && ok;
    for (const auto* m : mods)
    {
        ok = out.writeString (juce::String::fromUTF8 (m->getPersistentID().c_str())) && ok;
        ok = out.writeInt (m->groupId) && ok;
    }
    return ok;
}

bool VoxDocumentController::doRestoreObjectsFromStream (juce::ARAInputStream& in, const juce::ARARestoreObjectsFilter* filter) noexcept
{
    const auto magic = in.readInt64();
    if (magic == kArchiveV1)
    {
        VoxGroup g;
        g.settings.strength = std::clamp (in.readDouble(), 0.0, 1.0);
        g.settings.protect = std::clamp (in.readDouble(), 0.0, 1.0);
        g.settings.tightness = std::clamp (in.readDouble(), 0.0, 1.0);
        g.settings.maxShift = std::clamp (in.readInt(), 0, 4);
        g.settings.engine = std::clamp (in.readInt(), 0, 2);
        g.settings.harmony = in.readBool();
        alignedOn_ = in.readBool();
        {
            std::lock_guard<std::mutex> lk (groupsMutex_);
            groups_ = { g };
            nextGroupId_ = 2;
        }
        const auto count = in.readInt64();
        for (juce::int64 i = 0; i < count && ! in.failed(); ++i)
        {
            const auto id = in.readString();
            const bool guide = in.readBool();
            if (auto* m = filter->getAudioModificationToRestoreStateWithID<VoxAudioModification> (id.toRawUTF8())) { m->legacyGuide = guide; legacyPending_ = legacyPending_ || guide; }
        }
        markDirty();
        return ! in.failed();
    }
    if (magic != kArchiveV2) return false;
    alignedOn_ = in.readBool();
    exportWav_ = in.readBool();
    const int nextId = in.readInt();
    const int ng = in.readInt();
    std::vector<VoxGroup> gs;
    for (int i = 0; i < ng && ! in.failed(); ++i)
    {
        VoxGroup g;
        g.id = in.readInt();
        g.name = in.readString();
        g.autoGuide = in.readBool();
        g.guide.name = in.readString();
        g.guide.order = in.readInt();
        g.settings = readSettings (in);
        gs.push_back (g);
    }
    if (gs.empty() || gs.front().id != 1) gs.insert (gs.begin(), VoxGroup {});
    {
        std::lock_guard<std::mutex> lk (groupsMutex_);
        groups_ = gs;
        nextGroupId_ = std::max (nextId, 2);
        for (const auto& g : gs) nextGroupId_ = std::max (nextGroupId_, g.id + 1);
    }
    const auto count = in.readInt64();
    for (juce::int64 i = 0; i < count && ! in.failed(); ++i)
    {
        const auto id = in.readString();
        const int gid = in.readInt();
        if (auto* m = filter->getAudioModificationToRestoreStateWithID<VoxAudioModification> (id.toRawUTF8())) m->groupId = gid;
    }
    markDirty();
    return ! in.failed();
}

// ------------------------------------------------------------------------------------------------------------ playback
void VoxPlaybackRenderer::prepareToPlay (double sampleRate, int, int, juce::AudioProcessor::ProcessingPrecision, AlwaysNonRealtime)
{
    sampleRate_ = sampleRate;
}

bool VoxPlaybackRenderer::processBlock (juce::AudioBuffer<float>& buffer, juce::AudioProcessor::Realtime, const juce::AudioPlayHead::PositionInfo& pos) noexcept
{
    buffer.clear();
    auto* dc = juce::ARADocumentControllerSpecialisation::getSpecialisedDocumentController<VoxDocumentController> (getDocumentController());
    if (dc == nullptr || ! pos.getIsPlaying()) return true;
    const auto lock = dc->processingLock();
    if (! lock.isLocked()) return true;

    const int n = buffer.getNumSamples(), nch = buffer.getNumChannels();
    const juce::int64 t0 = pos.getTimeInSamples().orFallback (0);
    const auto block = juce::Range<juce::int64>::withStartAndLength (t0, n);
    const bool useAligned = dc->alignedEnabled();
    bool ok = true;

    for (auto* pr : getPlaybackRegions())
    {
        const auto range = pr->getSampleRange (sampleRate_, juce::ARAPlaybackRegion::IncludeHeadAndTail::no);
        const auto ov = block.getIntersectionWith (range);
        if (ov.isEmpty()) continue;
        auto src = dc->sourceAudio (pr->getAudioModification()->getAudioSource());
        if (! src || src->channels.empty() || std::abs (src->sampleRate - sampleRate_) > 0.5) { ok = false; continue; }
        auto res = useAligned ? dc->regionResult (pr) : nullptr;
        if (res && (res->songStart != range.getStart() || res->length != range.getLength() || std::abs (res->sampleRate - sampleRate_) > 0.5)) res = nullptr;
        const juce::int64 modOffset = pr->getStartInAudioModificationSamples() - range.getStart();
        for (int c = 0; c < nch; ++c)
        {
            float* d = buffer.getWritePointer (c);
            if (res)
            {
                const auto& a = res->aligned[(std::size_t) std::min<int> (c, (int) res->aligned.size() - 1)];
                for (juce::int64 s = ov.getStart(); s < ov.getEnd(); ++s) d[s - t0] += a[(std::size_t) (s - range.getStart())];
            }
            else
            {
                const auto& ch = src->channels[(std::size_t) std::min<int> (c, (int) src->channels.size() - 1)];
                for (juce::int64 s = ov.getStart(); s < ov.getEnd(); ++s)
                {
                    const auto idx = s + modOffset;
                    if (idx >= 0 && idx < (juce::int64) ch.size()) d[s - t0] += ch[(std::size_t) idx];
                }
            }
        }
    }
    return ok;
}

// --------------------------------------------------------------------------------------------------------------- glue
VoxDocumentController* voxDocumentControllerOf (juce::AudioProcessor& p)
{
    auto* ext = dynamic_cast<juce::AudioProcessorARAExtension*> (&p);
    if (ext == nullptr || ! ext->isBoundToARA()) return nullptr;
    return juce::ARADocumentControllerSpecialisation::getSpecialisedDocumentController<VoxDocumentController> (ext->getDocumentController());
}

const ARA::ARAFactory* JUCE_CALLTYPE createARAFactory()
{
    return juce::ARADocumentControllerSpecialisation::createARAFactory<VoxDocumentController>();
}

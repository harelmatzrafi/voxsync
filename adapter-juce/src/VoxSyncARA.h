// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
// VoxSync ARA mode: no capture. Put VoxSync (as an ARA extension) on the lead track and on each double track.
//
// Groups: group 1 ("Main") always exists and every clip starts in it. Add a group, name it, give it its own guide track and its own settings,
// and tick the clips that belong to it. A clip is aligned to the guide track of ITS group only, with that group's settings, so groups never affect
// one another. A clip on its group's guide track is the guide: it plays as recorded. Everything is aligned in the background (several clips at
// once) and played back aligned straight from the timeline.
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "align/Pipeline.h"

struct VoxSettings
{
    double strength = 1.0;   // 0..1
    double protect = 1.0;    // 0..1, consonants and breaths
    double tightness = 0.95; // 0..1
    double sustain = 0.85;   // smooth long notes 0..1: align only the start and end of held vowels, one smooth stretch in between
    double pitch = 0.0;      // pitch match 0..1
    int maxShift = 2;        // index into {0.5, 1, 1.5, 2, 3} s
    int engine = 0;          // 0 Signalsmith, 1 Rubber Band R2, 2 Rubber Band R3
    bool harmony = false;    // analysis insensitive to pitch (harmonies); pitch matching is off for harmonies
    bool matchLevel = false; // the double follows the guide's dynamics
    bool lockEdges = false;  // clips start and end exactly where they were
};

// A track, remembered by name (and position, if renamed) so a group still finds its guide when the project is reopened.
struct VoxTrackRef
{
    juce::String name;
    int order = -1;
};

struct VoxGroup
{
    int id = 1;
    juce::String name = "Main";
    bool autoGuide = true; // the top track is the guide
    VoxTrackRef guide;
    VoxSettings settings;
};

// Whole audio source, read once from the host, kept in memory (used for analysis and playback).
struct VoxSourceAudio
{
    double sampleRate = 44100.0;
    std::vector<std::vector<float>> channels;
    juce::int64 length() const { return channels.empty() ? 0 : (juce::int64) channels[0].size(); }
};

// Aligned audio of one double clip, in song samples.
struct VoxRegionResult
{
    double sampleRate = 44100.0;
    juce::int64 songStart = 0, length = 0;
    std::vector<std::vector<float>> aligned;
};

// What the plugin window draws for one clip: guide, double as recorded, double aligned. (min, max) pairs.
struct VoxPeaks
{
    double seconds = 0;
    std::vector<float> guide, dub, aligned;
    static constexpr int kPeaks = 1200;
};

class VoxAudioModification : public juce::ARAAudioModification
{
public:
    VoxAudioModification (juce::ARAAudioSource* source, ARA::ARAAudioModificationHostRef hostRef, const VoxAudioModification* clone)
        : juce::ARAAudioModification (source, hostRef, clone)
    {
        if (clone != nullptr) { groupId = clone->groupId; legacyGuide = clone->legacyGuide; }
    }
    int groupId = 1;          // the group this clip belongs to (message thread)
    bool legacyGuide = false; // projects saved by the first ARA version stored the guide per clip
};

class VoxDocumentController : public juce::ARADocumentControllerSpecialisation
{
public:
    using juce::ARADocumentControllerSpecialisation::ARADocumentControllerSpecialisation;
    ~VoxDocumentController() override;

    // ---- message thread (UI)
    enum class ClipState { Waiting, Working, Aligned, NoGuide, TooShort, Failed };
    struct TrackInfo { juce::ARARegionSequence* sequence = nullptr; juce::String name; juce::Colour colour; };
    struct ClipInfo
    {
        juce::ARAPlaybackRegion* region = nullptr;
        juce::String track;
        juce::Colour colour;
        double start = 0, end = 0; // song seconds
        int groupId = 1;
        bool isGuide = false;      // on its group's guide track
        ClipState state = ClipState::Waiting;
    };
    std::vector<VoxGroup> groups() const;
    VoxGroup group (int id) const;
    int addGroup (const juce::String& name);
    void removeGroup (int id);          // its clips go back to group 1; group 1 cannot be removed
    void updateGroup (const VoxGroup&);  // name, guide, settings
    std::vector<TrackInfo> trackList();
    std::vector<ClipInfo> clips();
    void setClipGroup (juce::ARAPlaybackRegion*, int groupId);
    juce::ARARegionSequence* guideTrackOf (int groupId);
    void setGuideTrack (int groupId, juce::ARARegionSequence*); // nullptr = automatic (top track)
    std::shared_ptr<const VoxPeaks> peaksFor (const juce::ARAPlaybackRegion*);
    void setAlignedEnabled (bool on) { alignedOn_ = on; }
    bool alignedEnabled() const { return alignedOn_.load(); }
    void setExportWav (bool on);
    bool exportWav() const { return exportWav_.load(); }
    juce::File exportFolder() const;
    void realignAll();
    juce::String statusText();
    bool busy() const { return workerRunning_.load() || dirty_.load() != 0; }

    // ---- audio thread
    std::shared_ptr<const VoxSourceAudio> sourceAudio (const void* audioSource);
    std::shared_ptr<const VoxRegionResult> regionResult (const void* playbackRegion);
    juce::ScopedTryReadLock processingLock() { return juce::ScopedTryReadLock { editLock_ }; }

protected:
    void willBeginEditing (juce::ARADocument*) override;
    void didEndEditing (juce::ARADocument*) override;
    void didUpdatePlaybackRegionProperties (juce::ARAPlaybackRegion*) override { markDirty(); }
    void didReorderRegionSequencesInDocument (juce::ARADocument*) override { markDirty(); }
    void didUpdateRegionSequenceProperties (juce::ARARegionSequence*) override { markDirty(); }
    void didEnableAudioSourceSamplesAccess (juce::ARAAudioSource*, bool enable) override { if (enable) markDirty(); }
    void willDestroyAudioSource (juce::ARAAudioSource*) override;

    juce::ARAAudioModification* doCreateAudioModification (juce::ARAAudioSource*, ARA::ARAAudioModificationHostRef,
                                                           const juce::ARAAudioModification* clone) noexcept override;
    juce::ARAPlaybackRenderer* doCreatePlaybackRenderer() noexcept override;
    bool doRestoreObjectsFromStream (juce::ARAInputStream&, const juce::ARARestoreObjectsFilter*) noexcept override;
    bool doStoreObjectsToStream (juce::ARAOutputStream&, const juce::ARAStoreObjectsFilter*) noexcept override;

private:
    struct GuidePiece { const void* source; juce::int64 srcStart, dstOffset, length; };
    struct Task
    {
        const void* region = nullptr;
        const void* dubSource = nullptr;
        juce::int64 dubStart = 0, length = 0, songStart = 0;
        double sampleRate = 44100.0;
        std::vector<GuidePiece> guide;
        juce::String analysisKey, trackName;
        VoxSettings settings;
    };
    struct SourceLoad { const void* source; juce::ARAAudioSourceReader* reader; double sampleRate; int channels; juce::int64 length; };
    struct RegionState
    {
        juce::String analysisKey, renderKey;
        std::shared_ptr<const align::Analysis> analysis;
        std::shared_ptr<const VoxPeaks> peaks;
        ClipState state = ClipState::Waiting;
    };

    void timerCallback();
    void markDirty (juce::uint32 delayMs = 300);
    void startWorker();
    void runJob (std::vector<SourceLoad> loads, std::vector<Task> tasks);
    void processTask (const Task&, bool& retry);
    juce::ARARegionSequence* findTrack (const VoxTrackRef&);
    VoxTrackRef refOf (juce::ARARegionSequence*);
    int groupOfClip (juce::ARAPlaybackRegion*);
    void migrateLegacyGuide();

    juce::ReadWriteLock editLock_;
    bool hostEditing_ = false;

    mutable std::mutex groupsMutex_;
    std::vector<VoxGroup> groups_ { VoxGroup {} };
    int nextGroupId_ = 2;
    bool legacyPending_ = false;
    std::atomic<bool> alignedOn_ { true }, exportWav_ { false };

    // readers live on the message thread; the worker only reads through them. Readers for destroyed sources wait in the graveyard until the worker is idle.
    std::map<const void*, std::unique_ptr<juce::ARAAudioSourceReader>> readers_;
    std::vector<std::unique_ptr<juce::ARAAudioSourceReader>> graveyard_;

    // published data (worker writes, audio thread reads)
    juce::SpinLock publishLock_;
    std::map<const void*, std::shared_ptr<const VoxSourceAudio>> sources_;
    std::map<const void*, std::shared_ptr<const VoxRegionResult>> results_;

    std::mutex stateMutex_;
    std::map<const void*, RegionState> states_;
    juce::String lastProblem_;

    std::thread worker_;
    std::atomic<bool> workerRunning_ { false }, cancel_ { false };
    std::atomic<int> dirty_ { 0 };
    std::atomic<juce::uint32> dirtyAt_ { 0 }; // earliest time (ms counter) the next job may start
    std::atomic<int> progressDone_ { 0 }, progressTotal_ { 0 };
    std::unique_ptr<juce::Timer> pump_; // message-thread timer that starts the background jobs
};

class VoxPlaybackRenderer : public juce::ARAPlaybackRenderer
{
public:
    using juce::ARAPlaybackRenderer::ARAPlaybackRenderer;
    void prepareToPlay (double sampleRate, int maximumSamplesPerBlock, int numChannels, juce::AudioProcessor::ProcessingPrecision,
                        AlwaysNonRealtime) override;
    void releaseResources() override {}
    bool processBlock (juce::AudioBuffer<float>&, juce::AudioProcessor::Realtime, const juce::AudioPlayHead::PositionInfo&) noexcept override;
    using juce::ARAPlaybackRenderer::processBlock;

private:
    double sampleRate_ = 44100.0;
};

// Finds the VoxSync document controller from any bound plugin instance (null when not running under ARA).
VoxDocumentController* voxDocumentControllerOf (juce::AudioProcessor&);

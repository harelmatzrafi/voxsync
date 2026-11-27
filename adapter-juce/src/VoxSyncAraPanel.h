// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
// The VoxSync window in ARA mode.
//   Group: pick a group (or "+ Add group"), rename it, delete it.
//   Guide: which track this group follows.
//   Clips: tick the clips that belong to this group. Click a clip to see it in the waveform view.
//   Settings on the right apply to the selected group only.
#include <juce_gui_basics/juce_gui_basics.h>
#include "SillageLook.h"
#include "VoxSyncARA.h"

class VoxClipList : public juce::Component
{
public:
    VoxClipList (VoxDocumentController&, const SillageTheme&);
    void refresh (int groupId);
    void paint (juce::Graphics&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    int preferredHeight() const;
    juce::ARAPlaybackRegion* selected() const { return selected_; }
    std::function<void()> onSelect;

private:
    int rowAt (int y) const;
    VoxDocumentController& dc_;
    const SillageTheme& t_;
    std::vector<VoxDocumentController::ClipInfo> clips_;
    std::map<int, juce::String> groupNames_;
    int groupId_ = 1, hover_ = -1;
    juce::ARAPlaybackRegion* selected_ = nullptr;
    static constexpr int kRowH = 30, kTickW = 34;
};

class VoxWaveView : public juce::Component
{
public:
    explicit VoxWaveView (const SillageTheme& t) : t_ (t) {}
    void setPeaks (std::shared_ptr<const VoxPeaks> p, const juce::String& message);
    void paint (juce::Graphics&) override;

private:
    const SillageTheme& t_;
    std::shared_ptr<const VoxPeaks> peaks_;
    juce::String message_;
};

class VoxAraPanel : public juce::Component, private juce::Timer
{
public:
    VoxAraPanel (VoxDocumentController&, const SillageTheme&);
    ~VoxAraPanel() override;
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void pushSettings();
    void pullGroup();
    void refreshGroupBox();
    void refreshGuideBox();
    void updateWave();

    VoxDocumentController& dc_;
    const SillageTheme& t_;
    int groupId_ = 1;
    bool pulling_ = false;
    std::vector<juce::ARARegionSequence*> guideChoices_;
    juce::ARAPlaybackRegion* waveClip_ = nullptr; // the clip the waveform view is showing
    juce::String groupsSig_, tracksSig_;

    juce::Label title_, status_, groupL_, nameL_, guideL_, clipsL_, settingsL_, viewL_;
    juce::Label strengthL_, tightnessL_, protectL_, sustainL_, pitchL_, maxShiftL_, analysisL_, engineL_;
    juce::ComboBox groupBox_, guideBox_, maxShift_, analysis_, engine_;
    juce::TextButton addGroup_ { "+ Add group" }, deleteGroup_ { "Delete" }, realign_ { "Re-align all" }, openFolder_ { "Open folder" };
    juce::TextEditor name_;
    juce::Slider strength_, tightness_, protect_, sustain_, pitch_;
    juce::ToggleButton matchLevel_ { "Match level to the guide" }, lockEdges_ { "Lock clip edges" };
    juce::ToggleButton aligned_ { "Aligned (A/B)" }, exportWav_ { "Save aligned clips as WAV" };
    VoxClipList list_;
    juce::Viewport listView_;
    VoxWaveView wave_;
};

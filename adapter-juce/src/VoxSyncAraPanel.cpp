// SPDX-License-Identifier: AGPL-3.0-or-later
#include "VoxSyncAraPanel.h"
#include <cmath>

namespace
{
using ClipState = VoxDocumentController::ClipState;

juce::String timeText (double s)
{
    const int m = (int) (s / 60.0);
    return juce::String (m) + ":" + juce::String (s - m * 60.0, 1).paddedLeft ('0', 4);
}

void styleLabel (juce::Label& l, const juce::String& text, juce::Colour c, float size = 14.f, bool bold = false)
{
    l.setText (text, juce::dontSendNotification);
    l.setColour (juce::Label::textColourId, c);
    l.setFont (juce::FontOptions (size, bold ? juce::Font::bold : juce::Font::plain));
}

void styleSlider (juce::Slider& s)
{
    s.setSliderStyle (juce::Slider::LinearHorizontal);
    s.setTextBoxStyle (juce::Slider::TextBoxRight, false, 52, 20);
    s.setRange (0.0, 100.0, 1.0);
    s.setTextValueSuffix (" %");
}
} // namespace

// ----------------------------------------------------------------------------------------------------------- clip list
VoxClipList::VoxClipList (VoxDocumentController& dc, const SillageTheme& t) : dc_ (dc), t_ (t) {}

int VoxClipList::preferredHeight() const { return std::max (1, (int) clips_.size()) * kRowH; }

void VoxClipList::refresh (int groupId)
{
    groupId_ = groupId;
    clips_ = dc_.clips();
    groupNames_.clear();
    for (const auto& g : dc_.groups()) groupNames_[g.id] = g.name;
    bool stillThere = false;
    for (const auto& c : clips_) stillThere = stillThere || c.region == selected_;
    if (! stillThere)
    {
        selected_ = nullptr;
        // show something useful right away: the first aligned clip of this group
        for (const auto& c : clips_)
            if (c.groupId == groupId_ && ! c.isGuide) { selected_ = c.region; break; }
        if (onSelect) onSelect();
    }
    const int h = preferredHeight();
    if (getHeight() != h) setSize (getWidth(), h);
    repaint();
}

int VoxClipList::rowAt (int y) const
{
    const int r = y / kRowH;
    return r >= 0 && r < (int) clips_.size() ? r : -1;
}

void VoxClipList::mouseMove (const juce::MouseEvent& e)
{
    const int r = rowAt (e.y);
    if (r != hover_) { hover_ = r; repaint(); }
    setMouseCursor (r >= 0 ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
}

void VoxClipList::mouseExit (const juce::MouseEvent&) { hover_ = -1; repaint(); }

void VoxClipList::mouseDown (const juce::MouseEvent& e)
{
    const int r = rowAt (e.y);
    if (r < 0) return;
    const auto& c = clips_[(std::size_t) r];
    if (e.x < kTickW)
    {
        // tick: the clip joins this group. Untick: it goes back to Main.
        if (c.groupId != groupId_) dc_.setClipGroup (c.region, groupId_);
        else if (groupId_ != 1) dc_.setClipGroup (c.region, 1);
    }
    selected_ = c.region;
    if (onSelect) onSelect();
    refresh (groupId_);
}

void VoxClipList::paint (juce::Graphics& g)
{
    g.fillAll (t_.panel);
    if (clips_.empty())
    {
        g.setColour (t_.dim);
        g.setFont (juce::FontOptions (14.f));
        g.drawText ("No clips yet: add VoxSync (ARA) to your lead track and your double tracks.", getLocalBounds().reduced (10, 0),
                    juce::Justification::centredLeft);
        return;
    }
    for (int i = 0; i < (int) clips_.size(); ++i)
    {
        const auto& c = clips_[(std::size_t) i];
        const bool mine = c.groupId == groupId_;
        auto row = juce::Rectangle<int> (0, i * kRowH, getWidth(), kRowH);
        auto bg = (i & 1) ? t_.laneAlt : t_.lane;
        if (i == hover_) bg = bg.brighter (0.08f);
        g.setColour (bg);
        g.fillRect (row);
        if (c.region == selected_)
        {
            g.setColour (t_.accent);
            g.drawRect (row, 2);
        }

        // tick box
        auto tick = row.removeFromLeft (kTickW).withSizeKeepingCentre (16, 16).toFloat();
        g.setColour (mine ? t_.accent : t_.dim.withAlpha (0.6f));
        if (mine) g.fillRoundedRectangle (tick, 3.f);
        else g.drawRoundedRectangle (tick, 3.f, 1.5f);
        if (mine)
        {
            juce::Path p;
            p.startNewSubPath (tick.getX() + 3.5f, tick.getCentreY());
            p.lineTo (tick.getX() + 7.f, tick.getBottom() - 4.f);
            p.lineTo (tick.getRight() - 3.f, tick.getY() + 4.f);
            g.setColour (t_.back);
            g.strokePath (p, juce::PathStrokeType (2.f));
        }

        auto r = row.reduced (4, 6);
        g.setColour (c.colour);
        g.fillRoundedRectangle (r.removeFromLeft (5).toFloat(), 2.f);
        r.removeFromLeft (8);

        // right: status
        auto right = r.removeFromRight (150);
        g.setFont (juce::FontOptions (13.f));
        if (! mine)
        {
            g.setColour (t_.dim);
            g.drawText ("in " + groupNames_[c.groupId], right, juce::Justification::centredRight, true);
        }
        else if (c.isGuide)
        {
            auto pill = right.removeFromRight (62).toFloat();
            g.setColour (t_.guide);
            g.fillRoundedRectangle (pill, pill.getHeight() / 2);
            g.setColour (t_.back);
            g.drawText ("GUIDE", pill, juce::Justification::centred);
        }
        else
        {
            juce::String s;
            juce::Colour col = t_.dim;
            switch (c.state)
            {
                case ClipState::Waiting: s = "waiting"; break;
                case ClipState::Working: s = "aligning..."; col = t_.accent; break;
                case ClipState::Aligned: s = juce::String::fromUTF8 ("\xe2\x9c\x93 aligned"); col = t_.aligned; break;
                case ClipState::NoGuide: s = "no guide under it"; col = t_.pink; break;
                case ClipState::TooShort: s = "too short"; col = t_.pink; break;
                case ClipState::Failed: s = "failed"; col = t_.pink; break;
            }
            g.setColour (col);
            g.drawText (s, right, juce::Justification::centredRight);
        }

        // time, then track name
        g.setColour (mine ? t_.text : t_.dim);
        g.setFont (juce::FontOptions (13.f));
        g.drawText (timeText (c.start) + " - " + timeText (c.end), r.removeFromRight (120), juce::Justification::centredLeft);
        g.setFont (juce::FontOptions (14.5f));
        g.drawText (c.track, r, juce::Justification::centredLeft, true);
    }
}

// ---------------------------------------------------------------------------------------------------------- wave view
void VoxWaveView::setPeaks (std::shared_ptr<const VoxPeaks> p, const juce::String& message)
{
    if (p == peaks_ && message == message_) return;
    peaks_ = std::move (p);
    message_ = message;
    repaint();
}

void VoxWaveView::paint (juce::Graphics& g)
{
    g.setColour (t_.panel);
    g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.f);
    if (peaks_ == nullptr || peaks_->guide.empty())
    {
        g.setColour (t_.dim);
        g.setFont (juce::FontOptions (14.f));
        g.drawText (message_, getLocalBounds().reduced (12), juce::Justification::centred, true);
        return;
    }
    // one scale for all three, from the recorded audio (a stray spike in the aligned audio cannot flatten the picture)
    float peak = 1e-4f;
    for (const auto* v : { &peaks_->guide, &peaks_->dub })
        for (float x : *v) if (std::isfinite (x)) peak = std::max (peak, std::abs (x));

    auto drawWave = [&] (const std::vector<float>& v, juce::Rectangle<float> area, juce::Colour col) {
        if (v.empty()) return;
        const int bins = (int) v.size() / 2;
        const float mid = area.getCentreY(), half = area.getHeight() * 0.48f / peak;
        juce::Path p;
        for (int x = 0; x < (int) area.getWidth(); ++x)
        {
            const int b0 = x * bins / (int) area.getWidth(), b1 = std::max (b0 + 1, (x + 1) * bins / (int) area.getWidth());
            float lo = 0, hi = 0;
            for (int b = b0; b < b1 && b < bins; ++b) { lo = std::min (lo, v[(std::size_t) b * 2]); hi = std::max (hi, v[(std::size_t) b * 2 + 1]); }
            const float lim = area.getHeight() * 0.5f;
            const float top = std::max (-lim, -hi * half), bottom = std::min (lim, -lo * half);
            p.addRectangle (area.getX() + (float) x, mid + top, 1.f, std::max (1.f, bottom - top));
        }
        g.setColour (col);
        g.fillPath (p);
    };

    auto r = getLocalBounds().toFloat().reduced (8.f, 6.f);
    auto legend = r.removeFromBottom (18.f);
    const float laneH = r.getHeight() / 2.f;
    auto before = r.removeFromTop (laneH).reduced (0, 3), after = r.reduced (0, 3);
    drawWave (peaks_->guide, before, t_.guide.withAlpha (0.55f));
    drawWave (peaks_->dub, before, t_.dub.withAlpha (0.6f));
    drawWave (peaks_->guide, after, t_.guide.withAlpha (0.55f));
    drawWave (peaks_->aligned, after, t_.aligned.withAlpha (0.6f));
    g.setColour (t_.border);
    g.drawHorizontalLine ((int) after.getY() - 2, after.getX(), after.getRight());
    g.setFont (juce::FontOptions (12.f, juce::Font::bold));
    g.setColour (t_.text);
    g.drawText ("BEFORE", before.withHeight (16.f).translated (4, 0), juce::Justification::topLeft);
    g.drawText ("AFTER", after.withHeight (16.f).translated (4, 0), juce::Justification::topLeft);

    g.setFont (juce::FontOptions (12.f));
    auto item = [&] (juce::Colour c, const juce::String& s) {
        g.setColour (c);
        g.fillRect (legend.removeFromLeft (12.f).withSizeKeepingCentre (12.f, 8.f));
        legend.removeFromLeft (5.f);
        g.setColour (t_.dim);
        g.drawText (s, legend.removeFromLeft (110.f), juce::Justification::centredLeft);
    };
    item (t_.guide, "guide");
    item (t_.dub, "double as recorded");
    item (t_.aligned, "double aligned");
    g.setColour (t_.dim);
    g.drawText (juce::String (peaks_->seconds, 1) + " s", legend, juce::Justification::centredRight);
}

// --------------------------------------------------------------------------------------------------------------- panel
VoxAraPanel::VoxAraPanel (VoxDocumentController& dc, const SillageTheme& t) : dc_ (dc), t_ (t), list_ (dc, t), wave_ (t)
{
    styleLabel (title_, "VoxSync", t.text, 22.f, true);
    styleLabel (status_, {}, t.text, 14.f);
    styleLabel (groupL_, "Group", t.text);
    styleLabel (nameL_, "Name", t.dim, 13.f);
    styleLabel (guideL_, "Guide track", t.text);
    styleLabel (clipsL_, "Clips  (tick the ones in this group, click one to see it below)", t.dim, 13.f);
    styleLabel (settingsL_, "Settings for this group", t.dim, 13.f);
    styleLabel (viewL_, {}, t.dim, 13.f);
    styleLabel (strengthL_, "Strength", t.text);
    styleLabel (tightnessL_, "Tightness", t.text);
    styleLabel (protectL_, "Protect consonants & breaths", t.text);
    styleLabel (sustainL_, "Smooth long notes", t.text);
    styleLabel (pitchL_, "Pitch match", t.text);
    styleLabel (maxShiftL_, "Max shift", t.text);
    styleLabel (analysisL_, "Material", t.text);
    styleLabel (engineL_, "Engine", t.text);

    sustainL_.setTooltip ("Held vowels: align only their start and end, one smooth stretch in between");
    pitchL_.setTooltip ("Gently bring the double's pitch to the guide's (small differences only, its own vibrato is kept)");
    lockEdges_.setTooltip ("The clip starts and ends exactly where it was");
    matchLevel_.setTooltip ("The double follows the guide's loudness changes (its own overall level is kept)");
    exportWav_.setTooltip ("Every aligned clip is also saved as a WAV file you can drag into any project");

    for (auto* s : { &strength_, &tightness_, &protect_, &sustain_, &pitch_ }) { styleSlider (*s); s->onValueChange = [this] { pushSettings(); }; }
    maxShift_.addItemList ({ "0.5 s", "1 s", "1.5 s", "2 s", "3 s" }, 1);
    analysis_.addItemList ({ "Doubles (same notes)", "Harmonies" }, 1);
    engine_.addItemList ({ "Signalsmith (natural)", "Rubber Band R2", "Rubber Band R3" }, 1);
    for (auto* c : { &maxShift_, &analysis_, &engine_ }) c->onChange = [this] { pushSettings(); };
    for (auto* b : { &matchLevel_, &lockEdges_ }) b->onClick = [this] { pushSettings(); };

    groupBox_.onChange = [this] {
        const int id = groupBox_.getSelectedId();
        if (id > 0 && id != groupId_) { groupId_ = id; pullGroup(); list_.refresh (groupId_); }
    };
    addGroup_.onClick = [this] {
        groupId_ = dc_.addGroup ("Group " + juce::String ((int) dc_.groups().size() + 1));
        refreshGroupBox();
        pullGroup();
        list_.refresh (groupId_);
        name_.grabKeyboardFocus();
        name_.selectAll();
    };
    deleteGroup_.onClick = [this] {
        if (groupId_ == 1) return;
        dc_.removeGroup (groupId_);
        groupId_ = 1;
        refreshGroupBox();
        pullGroup();
        list_.refresh (groupId_);
    };
    name_.setTextToShowWhenEmpty ("group name", t.dim);
    name_.setColour (juce::TextEditor::backgroundColourId, t.panel);
    name_.setColour (juce::TextEditor::textColourId, t.text);
    name_.setColour (juce::TextEditor::outlineColourId, t.border);
    name_.setColour (juce::TextEditor::focusedOutlineColourId, t.accent);
    auto commitName = [this] {
        auto g = dc_.group (groupId_);
        const auto n = name_.getText().trim();
        if (n.isEmpty() || n == g.name) { name_.setText (g.name, false); return; }
        g.name = n;
        dc_.updateGroup (g);
        refreshGroupBox();
    };
    name_.onReturnKey = commitName;
    name_.onFocusLost = commitName;

    guideBox_.onChange = [this] {
        if (pulling_) return;
        const int i = guideBox_.getSelectedItemIndex();
        dc_.setGuideTrack (groupId_, i <= 0 || i > (int) guideChoices_.size() ? nullptr : guideChoices_[(std::size_t) i - 1]);
        list_.refresh (groupId_);
    };

    aligned_.onClick = [this] { dc_.setAlignedEnabled (aligned_.getToggleState()); };
    exportWav_.onClick = [this] { dc_.setExportWav (exportWav_.getToggleState()); };
    openFolder_.onClick = [this] {
        auto f = dc_.exportFolder();
        f.createDirectory();
        f.startAsProcess();
    };
    realign_.onClick = [this] { dc_.realignAll(); };

    list_.onSelect = [this] { updateWave(); };
    listView_.setViewedComponent (&list_, false);
    listView_.setScrollBarsShown (true, false);

    for (juce::Component* c : std::initializer_list<juce::Component*> {
             &title_, &status_, &groupL_, &nameL_, &guideL_, &clipsL_, &settingsL_, &viewL_, &strengthL_, &tightnessL_, &protectL_, &sustainL_,
             &pitchL_, &maxShiftL_, &analysisL_, &engineL_, &groupBox_, &guideBox_, &maxShift_, &analysis_, &engine_, &addGroup_, &deleteGroup_,
             &realign_, &openFolder_, &name_, &strength_, &tightness_, &protect_, &sustain_, &pitch_, &matchLevel_, &lockEdges_, &aligned_,
             &exportWav_, &listView_, &wave_ })
        addAndMakeVisible (c);

    aligned_.setToggleState (dc_.alignedEnabled(), juce::dontSendNotification);
    exportWav_.setToggleState (dc_.exportWav(), juce::dontSendNotification);
    refreshGroupBox();
    pullGroup();
    list_.refresh (groupId_);
    timerCallback();
    startTimerHz (6);
}

VoxAraPanel::~VoxAraPanel() { stopTimer(); }

void VoxAraPanel::refreshGroupBox()
{
    const auto gs = dc_.groups();
    juce::String sig;
    bool found = false;
    for (const auto& g : gs) { sig << g.id << ":" << g.name << ";"; found = found || g.id == groupId_; }
    if (! found) groupId_ = 1;
    if (sig != groupsSig_)
    {
        groupsSig_ = sig;
        groupBox_.clear (juce::dontSendNotification);
        for (const auto& g : gs) groupBox_.addItem (g.name, g.id);
    }
    groupBox_.setSelectedId (groupId_, juce::dontSendNotification);
    deleteGroup_.setEnabled (groupId_ != 1);
}

void VoxAraPanel::refreshGuideBox()
{
    const auto tracks = dc_.trackList();
    const auto g = dc_.group (groupId_);
    juce::String sig;
    for (const auto& tr : tracks) sig << juce::String::toHexString ((juce::pointer_sized_int) tr.sequence) << tr.name << ";";
    pulling_ = true;
    if (sig != tracksSig_)
    {
        tracksSig_ = sig;
        guideChoices_.clear();
        guideBox_.clear (juce::dontSendNotification);
        guideBox_.addItem ("Top track (automatic)", 1);
        for (const auto& tr : tracks) { guideChoices_.push_back (tr.sequence); guideBox_.addItem (tr.name, (int) guideChoices_.size() + 1); }
    }
    int sel = 1;
    if (! g.autoGuide)
        if (auto* s = dc_.guideTrackOf (groupId_))
            for (std::size_t i = 0; i < guideChoices_.size(); ++i)
                if (guideChoices_[i] == s) sel = (int) i + 2;
    if (guideBox_.getSelectedId() != sel) guideBox_.setSelectedId (sel, juce::dontSendNotification);
    pulling_ = false;
}

void VoxAraPanel::pullGroup()
{
    const auto g = dc_.group (groupId_);
    const auto& s = g.settings;
    pulling_ = true;
    if (! name_.hasKeyboardFocus (true)) name_.setText (g.name, false);
    strength_.setValue (s.strength * 100.0, juce::dontSendNotification);
    tightness_.setValue (s.tightness * 100.0, juce::dontSendNotification);
    protect_.setValue (s.protect * 100.0, juce::dontSendNotification);
    sustain_.setValue (s.sustain * 100.0, juce::dontSendNotification);
    pitch_.setValue (s.pitch * 100.0, juce::dontSendNotification);
    maxShift_.setSelectedId (s.maxShift + 1, juce::dontSendNotification);
    analysis_.setSelectedId (s.harmony ? 2 : 1, juce::dontSendNotification);
    engine_.setSelectedId (s.engine + 1, juce::dontSendNotification);
    matchLevel_.setToggleState (s.matchLevel, juce::dontSendNotification);
    lockEdges_.setToggleState (s.lockEdges, juce::dontSendNotification);
    pitch_.setEnabled (! s.harmony);
    pitchL_.setEnabled (! s.harmony);
    deleteGroup_.setEnabled (groupId_ != 1);
    pulling_ = false;
    refreshGuideBox();
}

void VoxAraPanel::pushSettings()
{
    if (pulling_) return;
    auto g = dc_.group (groupId_);
    auto& s = g.settings;
    s.strength = strength_.getValue() / 100.0;
    s.tightness = tightness_.getValue() / 100.0;
    s.protect = protect_.getValue() / 100.0;
    s.sustain = sustain_.getValue() / 100.0;
    s.pitch = pitch_.getValue() / 100.0;
    s.maxShift = std::max (0, maxShift_.getSelectedId() - 1);
    s.harmony = analysis_.getSelectedId() == 2;
    s.engine = std::max (0, engine_.getSelectedId() - 1);
    s.matchLevel = matchLevel_.getToggleState();
    s.lockEdges = lockEdges_.getToggleState();
    pitch_.setEnabled (! s.harmony);
    pitchL_.setEnabled (! s.harmony);
    dc_.updateGroup (g);
}

void VoxAraPanel::updateWave()
{
    auto* sel = list_.selected();
    if (sel == nullptr) { wave_.setPeaks (nullptr, "Click a clip in the list to see it here."); viewL_.setText ({}, juce::dontSendNotification); return; }
    juce::String msg = "Aligning this clip...";
    for (const auto& c : dc_.clips())
        if (c.region == sel)
        {
            viewL_.setText (c.track + "   " + timeText (c.start) + " - " + timeText (c.end), juce::dontSendNotification);
            if (c.isGuide) msg = "This clip is the guide: it plays as recorded.";
            else if (c.state == ClipState::NoGuide) msg = "There is no guide audio under this clip.";
            else if (c.state == ClipState::TooShort) msg = "This clip is too short to align.";
            else if (c.state == ClipState::Failed) msg = "This clip could not be aligned.";
            if (c.isGuide) { wave_.setPeaks (nullptr, msg); return; }
            auto p = dc_.peaksFor (sel);
            // while a clip is being redone, keep showing what it looked like
            if (p == nullptr && sel == waveClip_ && (c.state == ClipState::Waiting || c.state == ClipState::Working)) return;
            waveClip_ = sel;
            wave_.setPeaks (std::move (p), msg);
            return;
        }
    wave_.setPeaks (nullptr, "Click a clip in the list to see it here.");
}

void VoxAraPanel::timerCallback()
{
    refreshGroupBox();
    refreshGuideBox();
    list_.refresh (groupId_);
    updateWave();
    status_.setText (dc_.statusText(), juce::dontSendNotification);
    if (aligned_.getToggleState() != dc_.alignedEnabled()) aligned_.setToggleState (dc_.alignedEnabled(), juce::dontSendNotification);
    resized();
}

void VoxAraPanel::paint (juce::Graphics& g) { g.fillAll (t_.back); }

void VoxAraPanel::resized()
{
    auto r = getLocalBounds().reduced (16, 12);

    // top: title, status, A/B, re-align
    auto top = r.removeFromTop (32);
    title_.setBounds (top.removeFromLeft (120));
    realign_.setBounds (top.removeFromRight (110).reduced (0, 2));
    top.removeFromRight (10);
    aligned_.setBounds (top.removeFromRight (130));
    status_.setBounds (top);
    r.removeFromTop (8);

    // group row
    auto row = r.removeFromTop (30);
    groupL_.setBounds (row.removeFromLeft (52));
    groupBox_.setBounds (row.removeFromLeft (190).reduced (0, 2));
    row.removeFromLeft (8);
    addGroup_.setBounds (row.removeFromLeft (110).reduced (0, 2));
    row.removeFromLeft (20);
    nameL_.setBounds (row.removeFromLeft (44));
    name_.setBounds (row.removeFromLeft (200).reduced (0, 2));
    row.removeFromLeft (8);
    deleteGroup_.setBounds (row.removeFromLeft (80).reduced (0, 2));
    r.removeFromTop (6);

    // guide row
    row = r.removeFromTop (30);
    guideL_.setBounds (row.removeFromLeft (90));
    guideBox_.setBounds (row.removeFromLeft (260).reduced (0, 2));
    r.removeFromTop (10);

    // bottom: WAV export row, then waveform view
    auto foot = r.removeFromBottom (28);
    exportWav_.setBounds (foot.removeFromLeft (220));
    openFolder_.setBounds (foot.removeFromLeft (110).reduced (0, 2));
    r.removeFromBottom (6);
    auto waveArea = r.removeFromBottom (juce::jlimit (120, 240, r.getHeight() / 3));
    viewL_.setBounds (r.removeFromBottom (20));
    wave_.setBounds (waveArea);
    r.removeFromBottom (4);

    // middle: clip list (left), group settings (right)
    auto side = r.removeFromRight (juce::jmin (400, r.getWidth() / 2));
    r.removeFromRight (14);
    clipsL_.setBounds (r.removeFromTop (20));
    r.removeFromTop (2);
    listView_.setBounds (r);
    list_.setSize (r.getWidth() - (list_.preferredHeight() > r.getHeight() ? listView_.getScrollBarThickness() : 0), list_.preferredHeight());

    settingsL_.setBounds (side.removeFromTop (20));
    side.removeFromTop (2);
    const int rowH = juce::jlimit (22, 30, side.getHeight() / 10);
    auto place = [&] (juce::Label& l, juce::Component& c) {
        auto line = side.removeFromTop (rowH);
        l.setBounds (line.removeFromLeft (180));
        c.setBounds (line.reduced (0, 1));
    };
    place (strengthL_, strength_);
    place (tightnessL_, tightness_);
    place (protectL_, protect_);
    place (sustainL_, sustain_);
    place (pitchL_, pitch_);
    place (maxShiftL_, maxShift_);
    place (analysisL_, analysis_);
    place (engineL_, engine_);
    matchLevel_.setBounds (side.removeFromTop (rowH));
    lockEdges_.setBounds (side.removeFromTop (rowH));
}

#include <JuceHeader.h>
#include "LibVlcPlayer.h"

#include <array>
#include <vector>
#include <deque>
#include <memory>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <atomic>
#include <limits>
#include <map>

namespace {
class ReadableLookAndFeel final : public juce::LookAndFeel_V4 {
public:
    static juce::Colour background() { return backgroundStorage(); }
    static juce::Colour panel() { return background().brighter(0.10f); }
    static juce::Colour neon() { return accentStorage(); }
    static void setPalette(juce::Colour bg, juce::Colour accent) {
        backgroundStorage() = bg;
        accentStorage() = accent;
    }
private:
    static juce::Colour& backgroundStorage() { static juce::Colour c(0xff050705); return c; }
    static juce::Colour& accentStorage() { static juce::Colour c(0xff39ff14); return c; }
public:
    static juce::Colour white() { return juce::Colour(0xfff4fff2); }
    static juce::String& selectedFontName() { static juce::String name("Tahoma"); return name; }
    static juce::Font uiFont(float height, int style = juce::Font::plain) {
        return juce::Font(juce::FontOptions(selectedFontName(), height, style));
    }

    ReadableLookAndFeel() {
        setColour(juce::ResizableWindow::backgroundColourId, background());
        setColour(juce::DocumentWindow::textColourId, white());
        setColour(juce::Label::textColourId, white());
        setColour(juce::TextButton::buttonColourId, panel());
        setColour(juce::TextButton::buttonOnColourId, neon().withAlpha(0.22f));
        setColour(juce::TextButton::textColourOffId, white());
        setColour(juce::TextButton::textColourOnId, neon());
        setColour(juce::ComboBox::backgroundColourId, panel());
        setColour(juce::ComboBox::textColourId, white());
        setColour(juce::ComboBox::outlineColourId, neon().withAlpha(0.8f));
        setColour(juce::ComboBox::arrowColourId, neon());
        setColour(juce::PopupMenu::backgroundColourId, background());
        setColour(juce::PopupMenu::textColourId, white());
        setColour(juce::PopupMenu::highlightedBackgroundColourId, neon());
        setColour(juce::PopupMenu::highlightedTextColourId, background());
        setColour(juce::TextEditor::backgroundColourId, panel());
        setColour(juce::TextEditor::textColourId, white());
        setColour(juce::TextEditor::highlightColourId, neon().withAlpha(0.35f));
        setColour(juce::TextEditor::outlineColourId, neon().withAlpha(0.65f));
        setColour(juce::TextEditor::focusedOutlineColourId, neon());
        setColour(juce::ScrollBar::thumbColourId, neon().withAlpha(0.8f));
    }

    juce::Font getTextButtonFont(juce::TextButton&, int) override {
        return ReadableLookAndFeel::uiFont(15.0f, juce::Font::bold);
    }
    juce::Font getComboBoxFont(juce::ComboBox&) override {
        return ReadableLookAndFeel::uiFont(14.0f);
    }
    juce::Font getLabelFont(juce::Label&) override {
        return ReadableLookAndFeel::uiFont(14.0f);
    }
    juce::Font getPopupMenuFont() override {
        return ReadableLookAndFeel::uiFont(14.0f);
    }
    void drawButtonBackground(juce::Graphics& g, juce::Button& button,
                              const juce::Colour&, bool highlighted, bool down) override {
        auto bounds = button.getLocalBounds().toFloat().reduced(0.7f);
        const bool selected = button.getToggleState();
        auto fill = (down || selected) ? neon().withAlpha(0.24f)
                   : highlighted ? neon().withAlpha(0.10f) : panel();
        g.setColour(fill);
        g.fillRoundedRectangle(bounds, 5.0f);
        g.setColour(neon().withAlpha(highlighted || down || selected ? 1.0f : 0.72f));
        g.drawRoundedRectangle(bounds, 5.0f, 1.1f);
    }
};
constexpr int PitchCount=12, MaxOctaves=11, MaxNotes=132, EffectCount=12;
constexpr std::array<int,EffectCount> SavedEffectIds{{0,1,2,3,6,7,8,9,10,11,12,13}};
const std::array<const char*,12> notes{"Do","Do#",u8"R\u00e9",u8"R\u00e9#","Mi","Fa","Fa#","Sol","Sol#","La","La#","Si"};
static juce::String noteLabel(int i){return juce::String::fromUTF8(notes[(size_t)(i%12)])+juce::String(1+i/12);}
static juce::Colour videoZoneColour(int index){static const juce::Colour colours[] = {juce::Colour(0xffff5656),juce::Colour(0xff45aaff),juce::Colour(0xff59dc82),juce::Colour(0xffffc34d),juce::Colour(0xffd18bff),juce::Colour(0xff45ded0),juce::Colour(0xffff7fc5),juce::Colour(0xffd7e45b)};return colours[juce::jlimit(0,7,index)];}
static juce::String midiKeyName(int note){return note>=24?noteLabel(note-24):juce::String("MIDI ")+juce::String(note);}
class MidiLearnButton final : public juce::TextButton {
public:
    using juce::TextButton::TextButton;
    std::function<void()> rightClicked;
    void mouseDown(const juce::MouseEvent& e) override {
        if(e.mods.isRightButtonDown()) { if(rightClicked) rightClicked(); return; }
        juce::TextButton::mouseDown(e);
    }
};

struct LooperMidiEvent { int timeMs=0; int note=0; bool noteOn=true; };
struct VideoState {
    juce::CriticalSection lock;
    std::atomic<int> looperCommand{0},looperMode{0},looperLengthSamples{0},looperPositionSamples{0};
    std::atomic<int> looperTargetSamples{0},looperBars{4};std::atomic<float> looperBpm{120.0f};std::atomic<bool> looperMetronomeEnabled{false};
    std::atomic<bool> looperUndoAvailable{false},looperMidiRecording{false},looperMidiPlaying{false};
    std::atomic<juce::uint32> looperMidiStartMs{0};
    std::atomic<int> looperMidiDurationMs{0},looperMidiLastElapsedMs{-1};
    std::vector<LooperMidiEvent> looperMidiEvents,looperMidiBackup;size_t looperMidiPlaybackIndex=0;
    juce::File file;
    std::array<std::vector<double>,MaxNotes> markers;
    std::array<std::array<std::vector<double>,MaxNotes>,4> videoMarkers;
    std::atomic<int> lastDetectedMidiNote{-1},lastDetectedMidiTrack{-1},lastDetectedMidiIndex{-1};
    std::atomic<juce::uint32> lastDetectedMidiMs{0};
    std::array<std::atomic<int>,4> videoZoneStart{{24,48,72,96}};
    std::array<std::atomic<int>,4> videoZoneEnd{{47,71,95,119}};
    std::array<std::atomic<int>,4> videoZoneColour{{0,1,2,3}};
    std::atomic<int> learnVideoZoneEdge{-1};
    std::atomic<bool> videoZonesEnabled{false};
    int octaveCount=1;
    double duration=0.0, playhead=0.0;
    std::deque<int> pendingTriggers;
    std::deque<int> pendingNoteOffs;
    int lastPlayedNote = -1;
    bool fadeVideoOnNoteOff = false;
    bool fadeAudioOnNoteOff = false;
    int fadeVideoDurationMs = 300;
    int fadeAudioDurationMs = 300;
    std::array<int,EffectCount> effectCC = [] { std::array<int,EffectCount> a{}; a.fill(-1); return a; }();
    std::array<float,EffectCount> effectValues{};
    int learnEffect = -1;
    std::atomic<int> reverbCC{-1}, stutterCC{-1};
    std::atomic<float> reverbAmount{0.0f}, stutterAmount{0.0f}, reverbSize{0.5f};
    std::atomic<bool> reverbEnabled{false}, delayEnabled{false}, chorusEnabled{false}, flangerEnabled{false};
    std::atomic<float> delayAmount{0.0f}, chorusAmount{0.0f}, flangerAmount{0.0f};
    std::atomic<float> masterVolume{1.0f};
    std::atomic<int> reverbStyle{0};
    std::atomic<float> bpm{120.0f};
    std::atomic<int> beatDivision{4};
    int learnAudioEffect = -1;
    std::function<void()> dispatchPlayback;
    std::array<std::array<std::atomic<int>, 16 * MaxNotes>, 4> riffSteps{};
    std::array<std::array<std::atomic<int>, 16 * MaxNotes>, 4> riffLengths{};
    std::array<std::atomic<bool>, 4> trackMuted{};
    std::array<std::atomic<int>, 4> trackMuteCC{{-1,-1,-1,-1}};
    std::array<std::array<std::atomic<bool>,16>,4> arrangementBlocks{};
    std::atomic<int> arrangementPositionStep{0}, arrangementLoopStart{0}, arrangementLoopEnd{16};
    std::atomic<int> selectedMidiVideoTrack{0};
    std::atomic<bool> arrangementLoopEnabled{false};
    std::atomic<int> learnTrackMute{-1};
    std::atomic<bool> riffPlaying{false}, riffPaused{false};
    std::atomic<int> riffResetCounter{0};
    std::atomic<int> riffBpm{120};
    std::atomic<int> riffNoteLength{4};
    VideoState() {
        for (auto& track : riffSteps) for (auto& step : track) step.store(0);
        for (auto& track : riffLengths) for (auto& length : track) length.store(4);
        for (auto& mute : trackMuted) mute.store(false);
        for (auto& track : arrangementBlocks) for (auto& block : track) block.store(false);
    }
};
static juce::String markerString(const std::vector<double>& v) {
    juce::StringArray a; for(double x:v) a.add(juce::String(x,6)); return a.joinIntoString(",");
}
static std::vector<double> parseMarkers(const juce::String& s) {
    std::vector<double> v; juce::StringArray a; a.addTokens(s,",",""); a.trim(); a.removeEmptyStrings();
    for(auto& x:a) { double d=x.getDoubleValue(); if(d>=0.0) v.push_back(d); }
    std::sort(v.begin(),v.end()); return v;
}

class MidiRouter final : private juce::MidiInputCallback {
public:
    explicit MidiRouter(std::shared_ptr<VideoState> s):state(std::move(s)){}
    ~MidiRouter() override { if(input) input->stop(); input.reset(); output.reset(); }
    juce::Array<juce::MidiDeviceInfo> inputs() const { return juce::MidiInput::getAvailableDevices(); }
    juce::Array<juce::MidiDeviceInfo> outputs() const { return juce::MidiOutput::getAvailableDevices(); }
    void openInput(const juce::String& id) { if(input) input->stop(); input.reset(); if(id.isNotEmpty()){input=juce::MidiInput::openDevice(id,this);if(input)input->start();} }
    void openOutput(const juce::String& id) { output.reset(); if(id.isNotEmpty())output=juce::MidiOutput::openDevice(id); }
private:
    void handleIncomingMidiMessage(juce::MidiInput*,const juce::MidiMessage& m) override {
        bool dispatch=false;
        std::function<void()> notify;
        {
            const juce::ScopedLock sl(state->lock);
            if(m.isController()) {
                const int cc = m.getControllerNumber();
                const float value = (float)m.getControllerValue() / 127.0f;
                const int muteLearn=state->learnTrackMute.load();
                if(muteLearn>=0 && muteLearn<4) {
                    state->trackMuteCC[(size_t)muteLearn].store(cc);
                    state->learnTrackMute.store(-1);
                    dispatch=true;
                } else {
                    for(int track=0;track<4;++track)
                        if(state->trackMuteCC[(size_t)track].load()==cc && cc>=0) {
                            if(value>=0.5f) state->trackMuted[(size_t)track].store(true);
                            else state->trackMuted[(size_t)track].store(false);
                            dispatch=true;
                        }
                }
                if(state->learnAudioEffect == 0) {
                    state->reverbCC.store(cc); state->reverbAmount.store(value); state->learnAudioEffect=-1; dispatch=true;
                } else if(state->learnAudioEffect == 1) {
                    state->stutterCC.store(cc); state->stutterAmount.store(value); state->learnAudioEffect=-1; dispatch=true;
                } else if(state->reverbCC.load() == cc && cc >= 0) {
                    state->reverbAmount.store(value); dispatch=true;
                } else if(state->stutterCC.load() == cc && cc >= 0) {
                    state->stutterAmount.store(value); dispatch=true;
                } else if(state->learnEffect >= 0 && state->learnEffect < EffectCount) {
                    state->effectCC[(size_t)state->learnEffect] = cc;
                    state->effectValues[(size_t)state->learnEffect] = value;
                    state->learnEffect = -1;
                    dispatch = true;
                } else {
                    for(size_t i=0;i<state->effectCC.size();++i)
                        if(state->effectCC[i] == cc) {
                            state->effectValues[i] = value;
                            dispatch = true;
                        }
                }
            }
            // The selected video is the only routing authority. Every video owns
            // an independent marker bank, so Do1 can exist on all four videos.
            auto mappedNote=[this](int midiNote) {
                const int noteIndex=midiNote-24;
                if(noteIndex<0 || noteIndex>=state->octaveCount*PitchCount || noteIndex>=MaxNotes)return -1;
                return juce::jlimit(0,3,state->selectedMidiVideoTrack.load())*MaxNotes+noteIndex;
            };
            if(m.isNoteOn()) {
                const int encoded=mappedNote(m.getNoteNumber());
                if(encoded>=0&&encoded<4*MaxNotes){const int track=encoded/MaxNotes,noteIndex=encoded%MaxNotes;
                    if(state->looperMidiRecording.load()){int t=(int)(juce::Time::getMillisecondCounter()-state->looperMidiStartMs.load());int d=state->looperMidiDurationMs.load();if(state->looperMode.load()==3&&d>0)t%=d;state->looperMidiEvents.push_back({juce::jmax(0,t),encoded,true});}
                    auto& list=state->videoMarkers[(size_t)track][(size_t)noteIndex];state->lastPlayedNote=noteIndex;state->lastDetectedMidiNote.store(m.getNoteNumber());state->lastDetectedMidiTrack.store(track);state->lastDetectedMidiIndex.store(noteIndex);state->lastDetectedMidiMs.store(juce::Time::getMillisecondCounter());
                    if(!list.empty()){double chosen=list.front(),best=std::abs(chosen-state->playhead);for(double t:list){double distance=std::abs(t-state->playhead);if(distance<best){best=distance;chosen=t;}}state->playhead=chosen;state->pendingTriggers.push_back(encoded);while(state->pendingTriggers.size()>128)state->pendingTriggers.pop_front();dispatch=true;}
                }
            }
            if(m.isNoteOff()){const int encoded=mappedNote(m.getNoteNumber());if(encoded>=0&&encoded<4*MaxNotes){state->pendingNoteOffs.push_back(encoded);while(state->pendingNoteOffs.size()>128)state->pendingNoteOffs.pop_front();if(state->looperMidiRecording.load()){int t=(int)(juce::Time::getMillisecondCounter()-state->looperMidiStartMs.load());int d=state->looperMidiDurationMs.load();if(state->looperMode.load()==3&&d>0)t%=d;state->looperMidiEvents.push_back({juce::jmax(0,t),encoded,false});}dispatch=true;}}
            if(dispatch) notify=state->dispatchPlayback;
        }
        // MIDI Player is a video-trigger player, not a MIDI sound generator.
        // Incoming notes and CCs are used only for clip triggers and effect control.
        // Never forward MIDI to a synthesizer or external instrument.
        if(notify) notify();
    }
    std::shared_ptr<VideoState> state;
    std::unique_ptr<juce::MidiInput> input;
    std::unique_ptr<juce::MidiOutput> output;
};

class MarkerTimeline final : public juce::Component {
public:
    explicit MarkerTimeline(std::shared_ptr<VideoState> s):state(std::move(s)){setMouseCursor(juce::MouseCursor::PointingHandCursor);setWantsKeyboardFocus(true);}
    std::function<void(int)> changed;
    std::function<void(double)> seeked;
    std::function<void()> previewStopped;
    std::function<void()> viewChanged;
    std::function<void(double,double)> analysisRangeChanged;
    double analysisStart=0.0, analysisEnd=-1.0;
    bool selectingAnalysis=false;
    void setAnalysisRange(double a,double b){analysisStart=juce::jlimit(0.0,duration,a);analysisEnd=juce::jlimit(0.0,duration,b);if(analysisEnd<analysisStart)std::swap(analysisStart,analysisEnd);repaint();}
    std::pair<double,double> getAnalysisRange() const {return {analysisStart,analysisEnd<0.0?duration:analysisEnd};}
    void setDuration(double d){duration=juce::jmax(0.01,d);analysisStart=0.0;analysisEnd=-1.0;selectingAnalysis=false;viewStart=juce::jlimit(0.0,juce::jmax(0.0,d-visibleDuration()),viewStart);repaint();}
    int requiredHeight() const { int n=1; { const juce::ScopedLock sl(state->lock); n=state->octaveCount*PitchCount; } return 25+n*22+82; }
    void refreshHeight(){setSize(getWidth(),requiredHeight());repaint();}
    void setWaveform(std::vector<float> peaks){waveform=std::move(peaks);repaint();}
    void paintPinnedWaveform(juce::Graphics& g,juce::Rectangle<int> bounds) const {
        auto r=bounds.toFloat(); const float left=78.0f,right=12.0f;
        g.setColour(ReadableLookAndFeel::panel());g.fillRoundedRectangle(r,4.0f);
        if(!waveform.empty()) {
            const double first=juce::jlimit(0.0,1.0,viewStart/duration);
            const double last=juce::jlimit(0.0,1.0,(viewStart+visibleDuration())/duration);
            const size_t begin=juce::jmin(waveform.size()-1,(size_t)(first*waveform.size()));
            const size_t finish=juce::jmax(begin+1,juce::jmin(waveform.size(),(size_t)std::ceil(last*waveform.size())));
            const int pixels=juce::jmax(1,(int)(r.getWidth()-left-right));
            const float mid=r.getCentreY(),half=r.getHeight()*0.40f;
            g.setColour(ReadableLookAndFeel::neon().withAlpha(0.92f));
            for(int px=0;px<pixels;++px) {
                const size_t a=begin+(size_t)(((juce::int64)px*(finish-begin))/pixels);
                const size_t b=juce::jmax(a+1,begin+(size_t)(((juce::int64)(px+1)*(finish-begin))/pixels));
                float peak=0.0f;for(size_t i=a;i<juce::jmin(finish,b);++i)peak=juce::jmax(peak,waveform[i]);
                const float h=juce::jlimit(1.0f,half,peak*half);g.drawVerticalLine((int)(left+px),mid-h,mid+h);
            }
        } else {
            g.setColour(juce::Colours::white.withAlpha(0.45f));g.setFont(ReadableLookAndFeel::uiFont(12.0f));
            g.drawText("Forme d'onde audio en attente",bounds,juce::Justification::centred);
        }
        if(analysisEnd>=0.0) {
            const float x1=left+(float)((analysisStart-viewStart)/visibleDuration())*(r.getWidth()-left-right);
            const float x2=left+(float)((analysisEnd-viewStart)/visibleDuration())*(r.getWidth()-left-right);
            g.setColour(ReadableLookAndFeel::neon().withAlpha(0.18f));
            g.fillRect(juce::Rectangle<float>(juce::jmin(x1,x2),r.getY(),std::abs(x2-x1),r.getHeight()));
        }
        double playhead=0.0;{const juce::ScopedLock sl(state->lock);playhead=state->playhead;}
        const float playX=left+(float)((playhead-viewStart)/visibleDuration())*(r.getWidth()-left-right);
        g.setColour(ReadableLookAndFeel::neon().withAlpha(0.95f));g.drawLine(playX,r.getY(),playX,r.getBottom(),1.5f);
        if(selectedMarkerTime>=0.0) { const float markerX=left+(float)((selectedMarkerTime-viewStart)/visibleDuration())*(r.getWidth()-left-right); g.setColour(ReadableLookAndFeel::neon().brighter(0.25f)); g.drawLine(markerX,r.getY(),markerX,r.getBottom(),2.4f); }
    }
    void seekPinned(float x,float width) {
        const double t=xToTime(x,0.0f,width);{const juce::ScopedLock sl(state->lock);state->playhead=t;}
        if(seeked)seeked(t);repaint();
    }
    void beginPinnedSelection(float x,float width){selectingAnalysis=true;analysisStart=xToTime(x,0.0f,width);analysisEnd=analysisStart;repaint();}
    void dragPinnedSelection(float x,float width){if(selectingAnalysis){analysisEnd=xToTime(x,0.0f,width);repaint();}}
    void endPinnedSelection(){
        if(!selectingAnalysis)return;selectingAnalysis=false;
        if(std::abs(analysisEnd-analysisStart)<0.02)analysisEnd=-1.0;
        else if(analysisEnd<analysisStart)std::swap(analysisStart,analysisEnd);
        if(analysisRangeChanged&&analysisEnd>=0.0)analysisRangeChanged(analysisStart,analysisEnd);repaint();
    }
    void focusMarker(int note) {
        double marker=-1.0;
        { const juce::ScopedLock sl(state->lock);
          if(note>=0 && note<(int)state->markers.size() && !state->markers[(size_t)note].empty())
              marker=state->markers[(size_t)note].front();
        }
        selectedMarkerTime=marker;
        if(marker>=0.0) {
            zoom=juce::jlimit(1.0,64.0,8.0);
            viewStart=juce::jlimit(0.0,juce::jmax(0.0,duration-visibleDuration()),marker-visibleDuration()*0.5);
        }
        repaint();
        if(viewChanged)viewChanged();
    }
    void setEraseMode(bool enabled){eraseMode=enabled;setMouseCursor(enabled?juce::MouseCursor::CrosshairCursor:juce::MouseCursor::PointingHandCursor);repaint();}
    bool deleteSelectedMarker() {
        if(selectedMarkerTime<0.0)return false;
        int foundNote=-1; size_t foundIndex=0; double best=0.05;
        {
            const juce::ScopedLock sl(state->lock);
            for(int note=0;note<MaxNotes;++note) {
                const auto& markers=state->markers[(size_t)note];
                for(size_t i=0;i<markers.size();++i) {
                    const double distance=std::abs(markers[i]-selectedMarkerTime);
                    if(distance<best){best=distance;foundNote=note;foundIndex=i;}
                }
            }
            if(foundNote>=0)state->markers[(size_t)foundNote].erase(state->markers[(size_t)foundNote].begin()+foundIndex);
        }
        if(foundNote<0)return false;
        selectedMarkerTime=-1.0;dragging=false;dragIndex=-1;
        if(changed)changed(foundNote);repaint();if(viewChanged)viewChanged();return true;
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(ReadableLookAndFeel::background());
        auto r=getLocalBounds().toFloat(); float left=78.0f, right=12.0f, top=25.0f;
        g.setColour(juce::Colour(0xffb8ffad)); g.setFont(ReadableLookAndFeel::uiFont(12.0f));
        g.drawText("Zoom x"+juce::String(zoom,1)+juce::String::fromUTF8(u8"   |   Molette : zoom   |   Maj + molette : d\u00e9placement"),48,2,(int)r.getWidth()-60,19,juce::Justification::centredLeft);
        const float trackArea=r.getHeight()-top-87.0f;
        int activeNotes=1;
        { const juce::ScopedLock sl(state->lock); activeNotes=state->octaveCount*PitchCount; }
        float trackH=trackArea/(float)juce::jmax(1,activeNotes);
        g.setFont(ReadableLookAndFeel::uiFont(13.0f,juce::Font::bold));
        for(int i=0;i<activeNotes;++i){
            float y=top+i*trackH;
            const int detectedIndex=state->lastDetectedMidiIndex.load();
            const int detectedTrack=state->lastDetectedMidiTrack.load();
            const bool detectedRow=(detectedIndex==i && detectedTrack==state->selectedMidiVideoTrack.load());
            const auto detectedColour=videoZoneColour(state->videoZoneColour[(size_t)juce::jlimit(0,3,detectedTrack)].load());
            g.setColour(detectedRow?detectedColour.withAlpha(0.38f):ReadableLookAndFeel::panel().darker(i%2?0.04f:0.12f));
            g.fillRect(left,y,r.getWidth()-left-right,trackH-1.0f);
            if(detectedRow){g.setColour(detectedColour);g.drawRect(juce::Rectangle<int>((int)left,(int)y,(int)(r.getWidth()-left-right),(int)trackH-1),2);}
            g.setColour(detectedRow?detectedColour.brighter(0.55f):juce::Colour(0xffd8ffd1));
            const int labelTrack=juce::jlimit(0,3,state->selectedMidiVideoTrack.load());
            const int labelMidi=state->videoZoneStart[(size_t)labelTrack].load()+i;
            g.drawText(midiKeyName(labelMidi),4,(int)y,68,(int)trackH,juce::Justification::centredLeft);
            const juce::ScopedLock sl(state->lock);
            for(double t:state->markers[(size_t)i]){
                float x=timeToX(t,left,r.getWidth()-left-right);
                g.setColour(ReadableLookAndFeel::neon());
                juce::Path p;p.addTriangle(x,y+3,x-5,y+trackH-4,x+5,y+trackH-4);g.fillPath(p);
                g.drawLine(x,y+trackH-5,x,y+trackH-1,1.0f);
            }
        }
        g.setColour(ReadableLookAndFeel::neon().withAlpha(0.95f));
        const float px=timeToX(state->playhead,left,r.getWidth()-left-right);
        g.drawLine(px,top,px,top+trackArea,1.3f);
        // Waveform is painted inside the same timeline component and uses exactly the same time transform as note markers.
        const float waveY=top+(float)activeNotes*trackH+5.0f;
        juce::Rectangle<float> waveBounds(left,waveY,r.getWidth()-left-right,72.0f);
        g.setColour(ReadableLookAndFeel::panel());g.fillRoundedRectangle(waveBounds,4.0f);
        if(!waveform.empty()) {
            const double first=juce::jlimit(0.0,1.0,viewStart/duration);
            const double last=juce::jlimit(0.0,1.0,(viewStart+visibleDuration())/duration);
            const size_t begin=juce::jmin(waveform.size()-1,(size_t)(first*waveform.size()));
            const size_t finish=juce::jmax(begin+1,juce::jmin(waveform.size(),(size_t)std::ceil(last*waveform.size())));
            const int pixels=juce::jmax(1,(int)waveBounds.getWidth());
            const float mid=waveBounds.getCentreY(),half=waveBounds.getHeight()*0.40f;
            g.setColour(ReadableLookAndFeel::neon().withAlpha(0.92f));
            for(int pxw=0;pxw<pixels;++pxw) {
                const size_t a=begin+(size_t)(((juce::int64)pxw*(finish-begin))/pixels);
                const size_t b=juce::jmax(a+1,begin+(size_t)(((juce::int64)(pxw+1)*(finish-begin))/pixels));
                float peak=0.0f;for(size_t i=a;i<juce::jmin(finish,b);++i)peak=juce::jmax(peak,waveform[i]);
                const float h=juce::jlimit(1.0f,half,peak*half);g.drawVerticalLine((int)(waveBounds.getX()+pxw),mid-h,mid+h);
            }
        } else {g.setColour(juce::Colours::white.withAlpha(0.45f));g.setFont(ReadableLookAndFeel::uiFont(12.0f));g.drawText("Forme d'onde audio en attente",waveBounds.toNearestInt(),juce::Justification::centred);}
        if(analysisEnd>=0.0){const float x1=timeToX(analysisStart,left,r.getWidth()-left-right),x2=timeToX(analysisEnd,left,r.getWidth()-left-right);g.setColour(ReadableLookAndFeel::neon().withAlpha(0.18f));g.fillRect(juce::Rectangle<float>(juce::jmin(x1,x2),waveBounds.getY(),std::abs(x2-x1),waveBounds.getHeight()));}
        const float wavePlayX=timeToX(state->playhead,left,r.getWidth()-left-right);g.setColour(ReadableLookAndFeel::neon().withAlpha(0.95f));g.drawLine(wavePlayX,waveBounds.getY(),wavePlayX,waveBounds.getBottom(),1.4f);
        if(selectedMarkerTime>=0.0){const float markerX=timeToX(selectedMarkerTime,left,r.getWidth()-left-right);g.setColour(ReadableLookAndFeel::neon().brighter(0.25f));g.drawLine(markerX,waveBounds.getY(),markerX,waveBounds.getBottom(),2.4f);}
    }
    void mouseDown(const juce::MouseEvent& e) override {
        grabKeyboardFocus();
        auto r=getLocalBounds().toFloat(); float left=78.0f,right=12.0f,top=25.0f;
        const float trackArea=r.getHeight()-top-87.0f;
        int activeNotes=1; { const juce::ScopedLock sl(state->lock); activeNotes=state->octaveCount*PitchCount; }
        float th=trackArea/(float)juce::jmax(1,activeNotes);
        float x=e.position.x; double clicked=xToTime(x,left,r.getWidth()-left-right);
        const float waveformTop=top+(float)activeNotes*th+5.0f;
        if(e.position.y>=waveformTop){if(e.mods.isShiftDown()){selectingAnalysis=true;analysisStart=clicked;analysisEnd=clicked;}else{ {const juce::ScopedLock sl(state->lock);state->playhead=clicked;}if(seeked)seeked(clicked);}repaint();return;}
        int row=juce::jlimit(0,activeNotes-1,(int)((e.position.y-top)/th));
        dragRow=row; dragIndex=-1; double best=visibleDuration()*8.0/juce::jmax(1.0f,r.getWidth()-90.0f);
        {const juce::ScopedLock sl(state->lock);auto& v=state->markers[(size_t)row];
         for(size_t i=0;i<v.size();++i){double dx=std::abs(v[i]-clicked);if(dx<best){best=dx;dragIndex=(int)i;}}}
        if(eraseMode){
            bool erased=false;
            if(dragIndex>=0){
                {
                    const juce::ScopedLock sl(state->lock);
                    auto& v=state->markers[(size_t)row];
                    if(dragIndex<(int)v.size()){v.erase(v.begin()+dragIndex);erased=true;}
                }
            }
            if(erased && changed)changed(row);
            dragging=false;repaint();return;
        }
        if(dragIndex>=0){dragging=true;{const juce::ScopedLock sl(state->lock);selectedMarkerTime=state->markers[(size_t)row][(size_t)dragIndex];}if(viewChanged)viewChanged();moveMarker(clicked);} else {dragging=false;{const juce::ScopedLock sl(state->lock);state->playhead=juce::jlimit(0.0,duration,clicked);}if(seeked)seeked(clicked);repaint();}
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        auto r=getLocalBounds().toFloat();
        if(selectingAnalysis) {
            analysisEnd=xToTime(e.position.x,78.0f,r.getWidth()-90.0f);
            repaint();
            return;
        }
        if(!dragging)return;
        double t=xToTime(e.position.x,78.0f,r.getWidth()-90.0f);moveMarker(t);
    }
    void mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& wheel) override {
        const float left=78.0f, right=12.0f;
        const double window=visibleDuration();
        if(e.mods.isShiftDown()) {
            viewStart=juce::jlimit(0.0,juce::jmax(0.0,duration-window),viewStart-wheel.deltaY*window*0.30);
        } else {
            const double anchor=xToTime(e.position.x,left,(float)getWidth()-left-right);
            const double ratio=juce::jlimit(0.0,1.0,(double(e.position.x)-double(left))/juce::jmax(1.0,double(getWidth())-double(left)-double(right)));
            zoom=juce::jlimit(1.0,64.0,zoom*(wheel.deltaY>0.0f?1.25:0.8));
            const double nextWindow=visibleDuration();
            viewStart=juce::jlimit(0.0,juce::jmax(0.0,duration-nextWindow),anchor-ratio*nextWindow);
        }
        repaint();
        if(viewChanged)viewChanged();
    }
    void mouseDoubleClick(const juce::MouseEvent&) override { zoom=1.0;viewStart=0.0;repaint();if(viewChanged)viewChanged(); }
    void mouseUp(const juce::MouseEvent&) override {
        if(selectingAnalysis) {
            selectingAnalysis=false;
            if(std::abs(analysisEnd-analysisStart)<0.02) analysisEnd=-1.0;
            else if(analysisEnd<analysisStart) std::swap(analysisStart,analysisEnd);
            if(analysisRangeChanged && analysisEnd>=0.0) analysisRangeChanged(analysisStart,analysisEnd);
            repaint();
            return;
        }
        const bool markerWasDragged = dragging && dragRow >= 0 && dragIndex >= 0;
        if(markerWasDragged){
            const juce::ScopedLock sl(state->lock);
            auto& v=state->markers[(size_t)dragRow];
            std::sort(v.begin(),v.end());
        }
        dragging=false;dragIndex=-1;
        // Stop the audio audition as soon as the user releases a dragged marker.
        if(markerWasDragged && previewStopped) previewStopped();
        // Clicking the waveform to seek must never regenerate every MIDI clip.
        if(markerWasDragged && changed)changed(dragRow);
    }
private:
    double visibleDuration() const { return duration/zoom; }
    double xToTime(float x,float left,float width) const { return juce::jlimit(0.0,duration,viewStart+((double)(x-left)/juce::jmax(1.0f,width))*visibleDuration()); }
    float timeToX(double t,float left,float width) const { return left+(float)((t-viewStart)/visibleDuration())*width; }
    void moveMarker(double t){
        { const juce::ScopedLock sl(state->lock);auto& v=state->markers[(size_t)dragRow];
          if(dragIndex>=0&&dragIndex<(int)v.size()) { v[(size_t)dragIndex]=juce::jlimit(0.0,duration,t); selectedMarkerTime=v[(size_t)dragIndex]; } }
        if(seeked) seeked(juce::jlimit(0.0,duration,t));
        repaint();
        if(viewChanged)viewChanged();
    }
    std::shared_ptr<VideoState> state;double duration=60.0,zoom=1.0,viewStart=0.0;bool dragging=false,eraseMode=false;int dragRow=-1,dragIndex=-1;std::vector<float> waveform;double selectedMarkerTime=-1.0;
};

class PinnedWaveform final : public juce::Component {
public:
    explicit PinnedWaveform(MarkerTimeline& t):timeline(t){}
    void paint(juce::Graphics& g) override {timeline.paintPinnedWaveform(g,getLocalBounds());}
    void mouseDown(const juce::MouseEvent& e) override {
        const float x=e.position.x-78.0f,width=juce::jmax(1.0f,(float)getWidth()-90.0f);
        if(e.mods.isShiftDown()){selecting=true;timeline.beginPinnedSelection(x,width);}
        else timeline.seekPinned(x,width);
    }
    void mouseDrag(const juce::MouseEvent& e) override {if(selecting)timeline.dragPinnedSelection(e.position.x-78.0f,juce::jmax(1.0f,(float)getWidth()-90.0f));}
    void mouseUp(const juce::MouseEvent&) override {if(selecting){selecting=false;timeline.endPinnedSelection();}}
private:
    MarkerTimeline& timeline;bool selecting=false;
};

class WaveformJob final : public juce::ThreadPoolJob {
public:
    WaveformJob(juce::File f,int detectionSensitivity,int mode,double rangeStart,double rangeEnd,std::function<void(std::vector<float>,std::vector<double>,juce::File)> cb)
        : ThreadPoolJob("Audio waveform and transient detection"),source(std::move(f)),sensitivity(juce::jlimit(1,10,detectionSensitivity)),detectionMode(juce::jlimit(1,3,mode)),analysisStart(juce::jmax(0.0,rangeStart)),analysisEnd(juce::jmax(rangeStart,rangeEnd)),callback(std::move(cb)) {}
    JobStatus runJob() override {
        constexpr int WaveformBins=180000,AnalysisSamples=441;
        std::vector<float> peaks(WaveformBins,0.0f),envelope;
        auto app=juce::File::getSpecialLocation(juce::File::currentApplicationFile).getParentDirectory();
        auto ffmpeg=app.getChildFile("ffmpeg.exe");
        auto cache=juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("MIDI Video Player").getChildFile("AudioCache");
        cache.createDirectory();
        const auto key=juce::String::toHexString(source.getFullPathName().hashCode64())+"_"+juce::String(source.getSize())+"_"+juce::String(source.getLastModificationTime().toMilliseconds());
        auto wav=cache.getChildFile(key+"_preview_44100_stereo.wav");
        if(ffmpeg.existsAsFile()&&source.existsAsFile()&&!wav.existsAsFile()){
            auto partial=cache.getChildFile(key+"_preview.partial.wav");
            juce::StringArray args;args.add(ffmpeg.getFullPathName());args.add("-hide_banner");args.add("-loglevel");args.add("error");args.add("-y");args.add("-i");args.add(source.getFullPathName());
            args.add("-vn");args.add("-ac");args.add("2");args.add("-ar");args.add("44100");args.add("-c:a");args.add("pcm_s16le");args.add(partial.getFullPathName());
            juce::ChildProcess process;
            if(process.start(args)&&process.waitForProcessToFinish(-1)&&partial.existsAsFile()&&partial.getSize()>44)partial.moveFileTo(wav);else partial.deleteFile();
        }
        if(wav.existsAsFile()){
            juce::AudioFormatManager fm;fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wav));
            if(reader&&reader->lengthInSamples>0){
                const auto total=reader->lengthInSamples;
                juce::AudioBuffer<float> buffer(juce::jmax(1,(int)reader->numChannels),8192);
                double windowEnergy=0.0;int windowSamples=0;
                for(juce::int64 offset=0;offset<total&&!shouldExit();offset+=8192){
                    int count=(int)juce::jmin((juce::int64)8192,total-offset);
                    if(!reader->read(&buffer,0,count,offset,true,reader->numChannels>1))break;
                    for(int i=0;i<count;++i){
                        float sumAbs=0.0f,sumSquares=0.0f;
                        for(int ch=0;ch<buffer.getNumChannels();++ch){float sample=buffer.getSample(ch,i);sumAbs+=std::abs(sample);sumSquares+=sample*sample;}
                        sumAbs/=buffer.getNumChannels();sumSquares/=buffer.getNumChannels();
                        int bin=juce::jmin(WaveformBins-1,(int)(((offset+i)*WaveformBins)/total));
                        peaks[(size_t)bin]=juce::jmax(peaks[(size_t)bin],sumAbs);
                        windowEnergy+=sumSquares;
                        if(++windowSamples>=AnalysisSamples){envelope.push_back((float)std::sqrt(windowEnergy/(double)windowSamples));windowEnergy=0.0;windowSamples=0;}
                    }
                }
                if(windowSamples>0)envelope.push_back((float)std::sqrt(windowEnergy/(double)windowSamples));
                float maximum=0.0f;for(float p:peaks)maximum=juce::jmax(maximum,p);
                if(maximum>0.0001f)for(auto& p:peaks)p/=maximum;
            }
        }
        std::vector<double> onsets;
        if(!envelope.empty()){
            const double rangeStart=juce::jmax(0.0,analysisStart);
            const double rangeEnd=juce::jmax(rangeStart,analysisEnd);
            const size_t firstSample=juce::jlimit((size_t)0,envelope.size()-1,(size_t)std::floor(rangeStart*100.0));
            const size_t lastSample=juce::jlimit(firstSample,envelope.size()-1,(size_t)std::ceil(rangeEnd*100.0));
            float maximum=0.0f;
            for(size_t i=firstSample;i<=lastSample;++i)maximum=juce::jmax(maximum,envelope[i]);
            const float relativeFloor[10]={0.62f,0.52f,0.42f,0.34f,0.27f,0.21f,0.16f,0.12f,0.085f,0.055f};
            const double minimumGap[10]={1.20,0.90,0.70,0.55,0.42,0.32,0.24,0.17,0.12,0.08};
            const int si=juce::jlimit(0,9,sensitivity-1);
            // Keep the original detector timing and sensitivity. The selected range
            // limits where events are collected, not how the detector behaves.
            double lastOnset=rangeStart-minimumGap[si];
            for(size_t i=juce::jmax((size_t)1,firstSample);i+1<envelope.size()&&i<=lastSample;++i){
                const float level=envelope[i];
                const double time=(double)i*0.01;
                if(time<rangeStart || time>rangeEnd) continue;
                bool accept=false;
                if(detectionMode==1){
                    float previous=0.0f;size_t lookback=juce::jmin((size_t)4,i);
                    for(size_t j=1;j<=lookback;++j)previous+=envelope[i-j];
                    if(lookback>0)previous/=(float)lookback;
                    const float riseRatio[10]={7.0f,6.0f,5.2f,4.5f,3.8f,3.2f,2.7f,2.2f,1.8f,1.45f};
                    const float threshold=juce::jmax(maximum*relativeFloor[si],previous*riseRatio[si]);
                    accept=level>=threshold&&level>previous+maximum*(0.012f+0.003f*(10-si));
                } else {
                    const float strongThreshold[10]={0.94f,0.88f,0.80f,0.72f,0.64f,0.56f,0.48f,0.38f,0.28f,0.18f};
                    const float noteThreshold[10]={0.82f,0.72f,0.62f,0.52f,0.43f,0.35f,0.28f,0.21f,0.14f,0.08f};
                    const float threshold=maximum*(detectionMode==2?strongThreshold[si]:noteThreshold[si]);
                    const bool peak=level>=envelope[i-1]&&level>envelope[i+1];
                    const float prominence=level-juce::jmin(envelope[i-1],envelope[i+1]);
                    accept=peak&&level>=threshold&&prominence>=maximum*(detectionMode==2?0.025f:0.012f);
                }
                if(accept&&time-lastOnset>=minimumGap[si]){
                    onsets.push_back(time);lastOnset=time;
                }
            }
        }
        if(callback&&!shouldExit()){
            auto cb=std::move(callback);
            juce::MessageManager::callAsync([cb=std::move(cb),data=std::move(peaks),starts=std::move(onsets),audio=wav]()mutable{
                cb(std::move(data),std::move(starts),audio.existsAsFile()?audio:juce::File{});
            });
        }
        return jobHasFinished;
    }
private:
    juce::File source;int sensitivity=2,detectionMode=1;double analysisStart=0.0,analysisEnd=std::numeric_limits<double>::max();
    std::function<void(std::vector<float>,std::vector<double>,juce::File)> callback;
};

struct PreparedClip
{
    std::vector<juce::Image> frames;
    std::shared_ptr<juce::AudioBuffer<float>> audio;
    double audioSampleRate = 44100.0;
    double sourceStart = 0.0;
};
using PreparedClipArray = std::array<PreparedClip, MaxNotes>;

class ClipAudioSource final : public juce::AudioSource {
public:
    void prepareToPlay(int, double rate) override { const juce::ScopedLock sl(lock); outputRate=juce::jmax(1.0,rate); }
    void releaseResources() override { const juce::ScopedLock sl(lock); voices.clear(); }
    void setClip(int track, int note, std::shared_ptr<juce::AudioBuffer<float>> audio,double rate) {
        if (!audio || audio->getNumSamples() == 0) return;
        const juce::ScopedLock sl(lock);
        // Each trigger owns an independent voice. A new note never rewinds or cuts
        // audio that is already playing. Bound the voice count to avoid runaway use.
        if (voices.size() >= 64) voices.erase(voices.begin());
        voices.push_back({track, note, std::move(audio), juce::jmax(1.0,rate), 0.0});
    }
    void pause(){const juce::ScopedLock sl(lock);paused=true;}
    void resume(){const juce::ScopedLock sl(lock);paused=false;}
    void stop(){const juce::ScopedLock sl(lock);voices.clear();paused=false;}
    void releaseNote(int track, int note, bool fade, int durationMs){const juce::ScopedLock sl(lock); const int total=juce::jmax(1,(int)std::round(outputRate*(double)juce::jlimit(10,5000,durationMs)/1000.0)); for(auto it=voices.begin();it!=voices.end();){if(it->track!=track || it->note!=note){++it;continue;}if(!fade){it=voices.erase(it);continue;}it->fadeTotalSamples=total;it->fadeRemainingSamples=total;it->fading=true;++it;}}
    void setMuted(bool value){const juce::ScopedLock sl(lock);muted=value;}
    void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) override {
        info.clearActiveBufferRegion();
        const juce::ScopedLock sl(lock);
        if(paused || voices.empty()) return;
        const int outChannels=info.buffer->getNumChannels();
        for(auto it=voices.begin();it!=voices.end();) {
            auto& v=*it;
            if(!v.clip || v.clip->getNumSamples()==0){it=voices.erase(it);continue;}
            const int sourceChannels=v.clip->getNumChannels();
            bool finished=false;
            for(int i=0;i<info.numSamples;++i) {
                const int index=(int)v.position;
                if(index>=v.clip->getNumSamples()){finished=true;break;}
                const int next=juce::jmin(index+1,v.clip->getNumSamples()-1);
                const float frac=(float)(v.position-index);
                const float gain=v.fading?(float)v.fadeRemainingSamples/(float)juce::jmax(1,v.fadeTotalSamples):1.0f;
                for(int ch=0;ch<outChannels;++ch) {
                    const int src=juce::jmin(ch,sourceChannels-1);
                    const float x=v.clip->getSample(src,index), y=v.clip->getSample(src,next);
                    info.buffer->addSample(ch,info.startSample+i,(x+(y-x)*frac)*gain*(muted?0.0f:1.0f));
                }
                if(v.fading && --v.fadeRemainingSamples<=0){finished=true;break;}
                v.position += v.sourceRate/outputRate;
            }
            if(finished) it=voices.erase(it); else ++it;
        }
    }
private:
    struct Voice {
        int track=0, note=-1;
        std::shared_ptr<juce::AudioBuffer<float>> clip;
        double sourceRate=44100.0, position=0.0;
        bool fading=false;
        int fadeRemainingSamples=0, fadeTotalSamples=0;
    };
    juce::CriticalSection lock;
    std::vector<Voice> voices;
    double outputRate=44100.0;
    bool paused=false, muted=false;
};

class TimelineAudioSource final : public juce::AudioSource
{
public:
    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override
    {
        const juce::ScopedLock sl(lock);
        outputRate = juce::jmax(1.0, sampleRate);
        scratch.setSize(2, juce::jmax(512, samplesPerBlockExpected * 2), false, false, true);
    }

    void releaseResources() override
    {
        const juce::ScopedLock sl(lock);
        playing = false;
        position = 0.0;
    }

    bool setFile(const juce::File& file)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> newReader(formats.createReaderFor(file));
        if (!newReader || newReader->lengthInSamples <= 0)
            return false;

        const juce::ScopedLock sl(lock);
        playing = false;
        reader = std::move(newReader);
        position = 0.0;
        sourceRate = juce::jmax(1.0, reader->sampleRate);
        return true;
    }

    void seekAndPlay(double seconds)
    {
        const juce::ScopedLock sl(lock);
        if (!reader)
            return;
        position = juce::jlimit(0.0, (double) reader->lengthInSamples - 1.0,
                                juce::jmax(0.0, seconds) * sourceRate);
        playing = true;
    }

    void stop()
    {
        const juce::ScopedLock sl(lock);
        playing = false;
    }

    void setMuted(bool shouldMute)
    {
        const juce::ScopedLock sl(lock);
        muted = shouldMute;
    }

    void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) override
    {
        info.clearActiveBufferRegion();
        const juce::ScopedLock sl(lock);
        if (!playing || !reader || info.numSamples <= 0)
            return;

        const double ratio = sourceRate / outputRate;
        const int needed = juce::jmin(scratch.getNumSamples(),
            juce::jmax(2, (int) std::ceil(info.numSamples * ratio) + 2));
        const auto start = (juce::int64) position;
        if (start >= reader->lengthInSamples)
        {
            playing = false;
            return;
        }
        const int available = (int) juce::jmin((juce::int64) needed, reader->lengthInSamples - start);
        scratch.clear();
        if (!reader->read(&scratch, 0, available, start, true, true))
        {
            playing = false;
            return;
        }

        const int sourceChannels = juce::jmax(1, (int) reader->numChannels);
        for (int i = 0; i < info.numSamples; ++i)
        {
            const double sourcePosition = position - start + i * ratio;
            const int index = (int) sourcePosition;
            if (index >= available)
            {
                playing = false;
                break;
            }
            const int next = juce::jmin(index + 1, available - 1);
            const float fraction = (float) (sourcePosition - index);
            for (int channel = 0; channel < info.buffer->getNumChannels(); ++channel)
            {
                const int sourceChannel = juce::jmin(channel, sourceChannels - 1);
                const float a = scratch.getSample(sourceChannel, index);
                const float b = scratch.getSample(sourceChannel, next);
                info.buffer->addSample(channel, info.startSample + i, (a + (b - a) * fraction) * (muted ? 0.0f : 1.0f));
            }
        }
        position += info.numSamples * ratio;
        if (position >= reader->lengthInSamples)
            playing = false;
    }
private:
    juce::CriticalSection lock;
    std::unique_ptr<juce::AudioFormatReader> reader;
    juce::AudioBuffer<float> scratch;
    double position = 0.0, sourceRate = 44100.0, outputRate = 44100.0;
    bool playing = false;
    bool muted = false;
};

class ClipFramePlayer final : public juce::Component, private juce::Timer
{public:
    explicit ClipFramePlayer(std::shared_ptr<VideoState> s) : state(std::move(s))
    {
        setOpaque(true);
        startTimerHz(FrameRate);
    }

    void setClips(PreparedClipArray, double secondsPerClip)
    {
        const juce::ScopedLock sl(lock);
        for (auto& trackClips : clips) trackClips = PreparedClipArray{};
        clipDuration = juce::jlimit(0.2, 8.0, secondsPerClip);
        activeClip = -1;
        playing = false;
        paused = false;
        fading = false;
        fadeAtClipEnd = false;
        currentImage = juce::Image();
        displayedFrame = -1;
        repaint();
    }

    void setClip(int track, int index, PreparedClip clip, double secondsPerClip)
    {
        if (track < 0 || track >= 4 || index < 0 || index >= MaxNotes)
            return;
        const juce::ScopedLock sl(lock);
        clips[(size_t) track][(size_t) index] = std::move(clip);
        clipDuration = juce::jlimit(0.2, 8.0, secondsPerClip);
        if (activeTrack == track && activeClip == index)
        {
            activeClip = -1;
            playing = false;
            paused = false;
            fading = false;
            fadeAtClipEnd = false;
            currentImage = juce::Image();
            displayedFrame = -1;
        }
        repaint();
    }

    void clearClip(int track, int index)
    {
        if (track < 0 || track >= 4 || index < 0 || index >= MaxNotes)
            return;
        const juce::ScopedLock sl(lock);
        clips[(size_t) track][(size_t) index] = PreparedClip{};
        if (activeTrack == track && activeClip == index)
        {
            activeClip = -1;
            playing = false;
            paused = false;
            fading = false;
            fadeAtClipEnd = false;
            currentImage = juce::Image();
            displayedFrame = -1;
        }
        repaint();
    }

    std::shared_ptr<juce::AudioBuffer<float>> audioForClip(int track, int index) const {
        const juce::ScopedLock sl(lock);
        return track>=0 && track<4 && index>=0 && index<MaxNotes ? clips[(size_t)track][(size_t)index].audio : nullptr;
    }
    double audioRateForClip(int track, int index) const {
        const juce::ScopedLock sl(lock);
        return track>=0 && track<4 && index>=0 && index<MaxNotes ? clips[(size_t)track][(size_t)index].audioSampleRate : 44100.0;
    }

    bool trigger(int track, int clipIndex)
    {
        {
            const juce::ScopedLock sl(lock);
            if (track < 0 || track >= 4 || clipIndex < 0 || clipIndex >= MaxNotes)
                return false;

            auto& clip = clips[(size_t) track][(size_t) clipIndex];
            if (clip.frames.empty() || !clip.frames.front().isValid())
                return false;

            activeClip = clipIndex;
            activeTrack = track;
            fading = false;
            fadeAtClipEnd = false;
            playing = true;
            paused = false;
            startTimeMs = juce::Time::getMillisecondCounter();
            pausedElapsedMs = 0;
            displayedFrame = 0;
            ++imageRevision;
            currentImage = clip.frames.front();
            echoHistory.clear();
        }
        repaint();
        return true;
    }

    void releaseNote(int track, int clipIndex, bool fade, int fadeMilliseconds)
    {
        const juce::ScopedLock sl(lock);
        if (activeTrack != track || activeClip != clipIndex) return;

        // A MIDI note-off must not truncate the prepared video clip.
        // Keep advancing frames until the clip's configured end, then apply
        // the selected video fade (if enabled). Audio release remains separate.
        fadeAtClipEnd = fade;
        fadeDurationMs = juce::jlimit(10, 5000, fadeMilliseconds);
        if (!playing && fadeAtClipEnd && currentImage.isValid() && !fading) {
            fading = true;
            fadeStartMs = juce::Time::getMillisecondCounter();
        }
        repaint();
    }

    void stop()
    {
        const juce::ScopedLock sl(lock);
        activeClip = -1;
        playing = false;
        paused = false;
        fading = false;
        fadeAtClipEnd = false;
        currentImage = juce::Image();
        displayedFrame = -1;
        ++imageRevision;
        repaint();
    }

    void pause()
    {
        const juce::ScopedLock sl(lock);
        if (playing && !paused)
        {
            pausedElapsedMs = juce::Time::getMillisecondCounter() - startTimeMs;
            paused = true;
        }
    }

    bool isPlaying() const
    {
        const juce::ScopedLock sl(lock);
        return playing && !paused;
    }

    double position() const
    {
        const juce::ScopedLock sl(lock);
        if (activeClip < 0)
            return 0.0;
        const auto elapsed = paused ? pausedElapsedMs
                                    : (juce::Time::getMillisecondCounter() - startTimeMs);
        return clips[(size_t) activeTrack][(size_t) activeClip].sourceStart
             + juce::jmin(clipDuration, (double) elapsed / 1000.0);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colours::black);
        juce::Image image;std::deque<juce::Image> ghosts;std::uint64_t revision=0;
        {const juce::ScopedLock sl(lock);image=currentImage;ghosts=echoHistory;revision=imageRevision;}
        if(image.isValid()) {
            std::array<float,EffectCount> fx{};
            {const juce::ScopedLock sl(state->lock);fx=state->effectValues;}
            if(fx[9]>0.005f&&!ghosts.empty()) {
                const int count=(int)ghosts.size();
                for(int i=0;i<count;++i) {
                    const auto& ghost=ghosts[(size_t)i];if(!ghost.isValid())continue;
                    const float age=(float)(count-i)/(float)(count+1);
                    g.setOpacity(fx[9]*0.62f*(1.0f-age*0.65f));
                    g.drawImageWithin(ghost,0,0,getWidth(),getHeight(),juce::RectanglePlacement::centred);
                }
                g.setOpacity(1.0f);
            }
            bool effectParametersChanged=!effectCacheValid;
            if(!effectParametersChanged) {
                for(size_t i=0;i<fx.size();++i) {
                    if(i!=9 && fx[i]!=cachedEffectValues[i]) { effectParametersChanged=true; break; }
                }
            }
            if(!effectCacheValid || revision!=cachedImageRevision || effectParametersChanged) {
                cachedEffectImage=applyVideoEffects(image,fx);
                cachedImageRevision=revision;
                cachedEffectValues=fx;
                effectCacheValid=true;
            }
            g.drawImageWithin(cachedEffectImage,0,0,getWidth(),getHeight(),juce::RectanglePlacement::centred);
        }
        float alpha = 0.0f;
        { const juce::ScopedLock sl(lock); if (fading) alpha = juce::jlimit(0.0f, 1.0f, (float)(juce::Time::getMillisecondCounter()-fadeStartMs)/(float)juce::jmax(1,fadeDurationMs)); }
        if (alpha > 0.0f) { g.setColour(juce::Colours::black.withAlpha(alpha)); g.fillAll(); }
    }

private:
    static constexpr int FrameRate = 24;

    juce::Image applyVideoEffects(const juce::Image& input, const std::array<float,EffectCount>& fx)
    {
        bool active = false;
        for(size_t i=0;i<fx.size();++i) if(i!=9 && fx[i] > 0.005f) { active = true; break; }
        if(!active || !input.isValid()) return input;

        juce::Image source = input;
        const int width = source.getWidth(), height = source.getHeight();
        juce::Image output(juce::Image::ARGB, width, height, true);
        juce::Image::BitmapData src(source, juce::Image::BitmapData::readOnly);
        juce::Image::BitmapData dst(output, juce::Image::BitmapData::writeOnly);
        juce::Random random((juce::int64)juce::Time::getMillisecondCounter() + (juce::int64)displayedFrame * 7919);
        const int pixelBlock = 1 + (int)std::round(fx[2] * 23.0f);
        const int rgbShift = (int)std::round(fx[4] * 12.0f);
        const int glitchShift = (int)std::round(fx[1] * juce::jmin(360.0f, (float)width * 0.40f));
        const float angle = fx[7] * juce::MathConstants<float>::twoPi;
        const float cs = std::cos(angle), sn = std::sin(angle);
        const float zoom = 1.0f + fx[10] * 1.5f;
        for(int y=0;y<height;++y) {
            const bool scanline = (y % 3) == 0;
            const int stripOffset = (glitchShift > 0 && random.nextFloat() < fx[1] * 0.32f)
                                  ? random.nextInt(juce::Range<int>(-glitchShift,glitchShift+1)) : 0;
            for(int x=0;x<width;++x) {
                float nx = ((float)x + 0.5f) / (float)width - 0.5f;
                float ny = ((float)y + 0.5f) / (float)height - 0.5f;
                float tx = (nx * cs + ny * sn) / zoom;
                float ty = (-nx * sn + ny * cs) / zoom;
                if(fx[8] > 0.0f) {
                    const float mirroredX = -tx;
                    tx = tx * (1.0f - fx[8]) + mirroredX * fx[8];
                }
                int sx = (int)std::round((tx + 0.5f) * (float)width - 0.5f);
                int sy = (int)std::round((ty + 0.5f) * (float)height - 0.5f);
                sx = juce::jlimit(0,width-1,((sx / pixelBlock) * pixelBlock) + stripOffset);
                sy = juce::jlimit(0,height-1,(sy / pixelBlock) * pixelBlock);
                const auto base = src.getPixelColour(sx,sy);
                const int shiftedX = juce::jlimit(0,width-1,sx+rgbShift);
                const int shiftedNegX = juce::jlimit(0,width-1,sx-rgbShift);
                float r = (float)src.getPixelColour(shiftedX,sy).getRed();
                float g = (float)base.getGreen();
                float b = (float)src.getPixelColour(shiftedNegX,sy).getBlue();
                if(fx[0] > 0.0f) {
                    const float grey = 0.299f*r + 0.587f*g + 0.114f*b;
                    r += (grey-r)*fx[0]; g += (grey-g)*fx[0]; b += (grey-b)*fx[0];
                }
                if(fx[6] > 0.0f) {
                    auto colour = juce::Colour((juce::uint8)juce::jlimit(0.0f,255.0f,r),
                                               (juce::uint8)juce::jlimit(0.0f,255.0f,g),
                                               (juce::uint8)juce::jlimit(0.0f,255.0f,b));
                    const float hue = std::fmod(colour.getHue() + fx[6], 1.0f);
                    colour = juce::Colour::fromHSV(hue, colour.getSaturation(), colour.getBrightness(), 1.0f);
                    r = (float)colour.getRed(); g = (float)colour.getGreen(); b = (float)colour.getBlue();
                }
                // The former saturation slot now drives a chaotic temporal stutter
                // in the frame player; no per-pixel colour operation is needed here.
                if(fx[5] > 0.0f) {
                    const float lineGain = scanline ? (1.0f - fx[5]*0.55f) : 1.0f;
                    const float noise = (random.nextFloat()-0.5f)*fx[5]*55.0f;
                    r = r*lineGain+noise; g = g*lineGain+noise; b = b*lineGain+noise;
                }
                dst.setPixelColour(x,y,juce::Colour((juce::uint8)juce::jlimit(0.0f,255.0f,r),
                    (juce::uint8)juce::jlimit(0.0f,255.0f,g),
                    (juce::uint8)juce::jlimit(0.0f,255.0f,b),base.getAlpha()));
            }
        }
        return output;
    }

    void timerCallback() override
    {
        bool changed = false;
        {
            const juce::ScopedLock sl(lock);
            if (fading) { if (juce::Time::getMillisecondCounter()-fadeStartMs >= (juce::uint32)fadeDurationMs) { fading=false; activeClip=-1; currentImage=juce::Image(); displayedFrame=-1; changed=true; } else changed=true; }
            if (activeClip >= 0 && !paused && playing)
            {
                const auto& clip = clips[(size_t) activeTrack][(size_t) activeClip];
                if (!clip.frames.empty()) {
                    const auto elapsedMs = juce::Time::getMillisecondCounter() - startTimeMs;
                    int wanted = juce::jlimit(0, (int) clip.frames.size() - 1,
                        (int) ((double) elapsedMs * FrameRate / 1000.0));
                    float stutter = 0.0f;
                    { const juce::ScopedLock effectLock(state->lock); stutter = state->effectValues[3]; }
                    const int elapsedFrames = (int)((double)elapsedMs * FrameRate / 1000.0);
                    if (stutter > 0.005f) {
                        const int segmentFrames = juce::jmax(1, juce::jmin((int)clip.frames.size(), 12 - (int)std::round(stutter * 10.0f)));
                        const int cycleFrames = juce::jmax(segmentFrames,
                            (int)std::round((double)FrameRate / (1.0 + stutter * 11.0)));
                        wanted = (elapsedFrames % cycleFrames) % segmentFrames;
                    }
                    float chaos = 0.0f;
                    { const juce::ScopedLock effectLock(state->lock); chaos = state->effectValues[11]; }
                    if (chaos > 0.005f && clip.frames.size() > 1) {
                        const int burst = juce::jmax(1, (int)std::round(1.0f + (1.0f-chaos)*7.0f));
                        const int cycle = juce::jmax(1, (int)std::round(FrameRate * (0.32f - chaos*0.27f)));
                        const int phase = elapsedFrames % cycle;
                        const int seed = (elapsedFrames / cycle) * 7919 + activeTrack * 104729 + activeClip * 131;
                        juce::Random rng(seed);
                        if (phase < burst || rng.nextFloat() < chaos * 0.22f)
                            wanted = rng.nextInt((int)clip.frames.size());
                        else
                            wanted = juce::jmax(0, wanted - (int)std::round(chaos * (float)(wanted % 9)));
                    }
                    if (wanted < (int) clip.frames.size() && wanted != displayedFrame) {
                        const auto& next = clip.frames[(size_t) wanted];
                        if(next.isValid()) {
                            if(currentImage.isValid()){echoHistory.push_back(currentImage);while(echoHistory.size()>4)echoHistory.pop_front();}
                            currentImage=next;displayedFrame=wanted;++imageRevision;changed=true;
                        }
                    }
                    if (elapsedMs >= (std::uint32_t) (clipDuration * 1000.0) && playing) {
                        playing = false;
                        if (fadeAtClipEnd && currentImage.isValid()) {
                            fading = true;
                            fadeStartMs = juce::Time::getMillisecondCounter();
                        } else {
                            activeClip = -1;
                            currentImage = juce::Image();
                            displayedFrame = -1;
                            ++imageRevision;
                            changed = true;
                        }
                    }
                }
            }
        }
        if (changed)
            repaint();
    }

    std::shared_ptr<VideoState> state;
    mutable juce::CriticalSection lock;
    std::array<PreparedClipArray, 4> clips{};
    juce::Image currentImage;
    std::deque<juce::Image> echoHistory;
    std::uint64_t imageRevision = 0;
    std::uint64_t cachedImageRevision = std::numeric_limits<std::uint64_t>::max();
    std::array<float,EffectCount> cachedEffectValues{};
    juce::Image cachedEffectImage;
    bool effectCacheValid = false;
    int activeClip = -1;
    int activeTrack = 0;
    int displayedFrame = -1;
    bool playing = false;
    bool paused = false;
    bool fading = false;
    bool fadeAtClipEnd = false;
    std::uint32_t fadeStartMs = 0;
    int fadeDurationMs=300;
    double clipDuration = 3.0;
    std::uint32_t startTimeMs = 0;
    std::uint32_t pausedElapsedMs = 0;
};

struct ClipPreloadFeedback
{
    juce::CriticalSection lock;
    double progress = 0.0;
    bool running = false;
    int noteIndex = -1;
    juce::String message = juce::String::fromUTF8(u8"S\u00e9lectionne une note et clique sur Pr\u00e9charger.");
};

class ClipPreloadJob final : public juce::ThreadPoolJob
{
public:
    ClipPreloadJob(juce::File sourceFile,
                   int note,
                   double startSeconds,
                   double secondsPerClip,
                   std::shared_ptr<ClipPreloadFeedback> feedbackState,
                   std::function<void(int, PreparedClip, juce::String, bool)> finished)
        : ThreadPoolJob("Preload selected MIDI clip"),
          source(std::move(sourceFile)),
          noteIndex(juce::jlimit(0, MaxNotes-1, note)),
          markerStart(juce::jmax(0.0, startSeconds)),
          clipDuration(juce::jlimit(0.2, 8.0, secondsPerClip)),
          feedback(std::move(feedbackState)),
          callback(std::move(finished))
    {
    }

    JobStatus runJob() override
    {
        PreparedClip prepared;
        juce::String message;
        bool success = false;
        const auto noteName = noteLabel(noteIndex);
        const int expectedFrames = juce::jmax(1, (int) std::round(clipDuration * FramesPerSecond));

        auto setFeedback = [this](double value, const juce::String& text)
        {
            if (!feedback)
                return;
            const juce::ScopedLock sl(feedback->lock);
            feedback->progress = juce::jlimit(0.0, 1.0, value);
            feedback->message = text;
        };

        auto appFolder = juce::File::getSpecialLocation(juce::File::currentApplicationFile)
                             .getParentDirectory();
        auto ffmpeg = appFolder.getChildFile("ffmpeg.exe");

        if (!source.existsAsFile())
            message = juce::String::fromUTF8(u8"Impossible de pr\u00e9charger : vid\u00e9o source introuvable.");
        else if (!ffmpeg.existsAsFile())
            message = juce::String::fromUTF8(u8"Impossible de pr\u00e9charger : ffmpeg.exe absent du dossier du logiciel.");
        else
        {
            auto cacheRoot = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                                 .getChildFile("MIDI Video Player")
                                 .getChildFile("ClipCache");
            cacheRoot.createDirectory();

            juce::String cacheKey = "manual_v5_24fps_854x480_audio_"
                                  + juce::String::toHexString(source.getFullPathName().hashCode64())
                                  + "_" + juce::String::toHexString(source.getSize())
                                  + "_" + juce::String(source.getLastModificationTime().toMilliseconds())
                                  + "_note" + juce::String(noteIndex)
                                  + "_start" + juce::String((juce::int64) std::llround(markerStart * 1000.0))
                                  + "_dur" + juce::String((int) std::llround(clipDuration * 1000.0));

            // The JPEG cache remains on disk; decoded images are also loaded into RAM.
            // Every marker position has a distinct cache folder.
            auto noteFolder = cacheRoot.getChildFile(cacheKey);
            auto completeFlag = noteFolder.getChildFile("complete.txt");
            juce::Array<juce::File> found;
            noteFolder.findChildFiles(found, juce::File::findFiles, false, "*.jpg");

            if (!completeFlag.existsAsFile() || found.isEmpty())
            {
                noteFolder.deleteRecursively();
                noteFolder.createDirectory();

                setFeedback(0.01, "Extraction " + noteName + juce::String::fromUTF8(u8" : pr\u00e9paration du clip..."));
                auto outputPattern = noteFolder.getChildFile("frame_%05d.jpg");
                juce::StringArray args;
                args.add(ffmpeg.getFullPathName());
                args.add("-hide_banner");
                args.add("-loglevel"); args.add("error");
                args.add("-threads"); args.add("1");
                args.add("-y");
                args.add("-ss"); args.add(juce::String(markerStart, 3));
                args.add("-i"); args.add(source.getFullPathName());
                args.add("-t"); args.add(juce::String(clipDuration, 3));
                args.add("-an");
                args.add("-vf");
                args.add("fps=24,scale=854:480:force_original_aspect_ratio=decrease,pad=854:480:(ow-iw)/2:(oh-ih)/2,setsar=1");
                args.add("-q:v"); args.add("5");
                args.add("-start_number"); args.add("0");
                args.add(outputPattern.getFullPathName());

                juce::ChildProcess process;
                if (!process.start(args))
                {
                    message = juce::String::fromUTF8(u8"FFmpeg n'a pas pu d\u00e9marrer pour ") + noteName + ".";
                }
                else
                {
                    juce::uint32 lastScan = 0;
                    while (!process.waitForProcessToFinish(120) && !shouldExit())
                    {
                        const auto now = juce::Time::getMillisecondCounter();
                        if (now - lastScan >= 180)
                        {
                            lastScan = now;
                            juce::Array<juce::File> current;
                            noteFolder.findChildFiles(current, juce::File::findFiles, false, "*.jpg");
                            const int count = current.size();
                            const double fraction = juce::jlimit(0.0, 1.0,
                                (double) count / (double) expectedFrames);
                            setFeedback(0.02 + 0.58 * fraction,
                                "Extraction " + noteName + " : " + juce::String(count)
                                + " / " + juce::String(expectedFrames) + " images");
                        }
                    }

                    if (shouldExit())
                    {
                        process.kill();
                        process.waitForProcessToFinish(1000);
                        return jobHasFinished;
                    }
                }
            }

            if (message.isEmpty())
            {
                found.clear();
                noteFolder.findChildFiles(found, juce::File::findFiles, false, "*.jpg");
                std::vector<juce::File> frameFiles;
                for (const auto& file : found)
                    frameFiles.push_back(file);
                std::sort(frameFiles.begin(), frameFiles.end(),
                          [](const juce::File& a, const juce::File& b)
                          {
                              return a.getFileName() < b.getFileName();
                          });

                const int total = (int) frameFiles.size();
                if (total == 0)
                {
                    message = "Aucune image extraite pour " + noteName
                            + juce::String::fromUTF8(u8". V\u00e9rifie le format de la vid\u00e9o et le marqueur.");
                }
                else
                {
                    // FFmpeg has finished writing this marker's JPEG cache.
                    // Mark it complete before RAM decoding so a cancelled RAM pass
                    // can resume from disk without extracting the video again.
                    completeFlag.replaceWithText("ready");
                    setFeedback(0.62, "Chargement en RAM de " + noteName + " : 0 / "
                                      + juce::String(total) + " images");
                    for (int i = 0; i < total; ++i)
                    {
                        if (shouldExit())
                            return jobHasFinished;

                        auto image = juce::ImageFileFormat::loadFrom(frameFiles[(size_t) i]);
                        if (image.isValid())
                            prepared.frames.push_back(std::move(image));

                        const double fraction = (double) (i + 1) / (double) total;
                        setFeedback(0.62 + 0.37 * fraction,
                            "Chargement en RAM de " + noteName + " : "
                            + juce::String(i + 1) + " / " + juce::String(total) + " images");
                    }

                    if (!prepared.frames.empty())
                    {
                        prepared.sourceStart = markerStart;
                        // Extract the matching source audio to a compact PCM cache,
                        // then decode it into RAM before the MIDI clip is made ready.
                        auto audioFile = noteFolder.getChildFile("audio_44100_stereo.wav");
                        if (!audioFile.existsAsFile()) {
                            auto partialAudioFile = noteFolder.getChildFile("audio_44100_stereo.partial.wav");
                            juce::StringArray audioArgs;
                            audioArgs.add(ffmpeg.getFullPathName()); audioArgs.add("-hide_banner");
                            audioArgs.add("-loglevel"); audioArgs.add("error"); audioArgs.add("-y");
                            audioArgs.add("-ss"); audioArgs.add(juce::String(markerStart,3));
                            audioArgs.add("-i"); audioArgs.add(source.getFullPathName());
                            audioArgs.add("-t"); audioArgs.add(juce::String(clipDuration,3));
                            audioArgs.add("-vn"); audioArgs.add("-map"); audioArgs.add("0:a:0?");
                            audioArgs.add("-ac"); audioArgs.add("2"); audioArgs.add("-ar"); audioArgs.add("44100");
                            audioArgs.add("-c:a"); audioArgs.add("pcm_s16le"); audioArgs.add(partialAudioFile.getFullPathName());
                            juce::ChildProcess audioProcess;
                            if(audioProcess.start(audioArgs)) {
                                bool finishedAudio=false;
                                while(!finishedAudio && !shouldExit())
                                    finishedAudio=audioProcess.waitForProcessToFinish(120);
                                if(shouldExit()) { audioProcess.kill(); audioProcess.waitForProcessToFinish(1000); return jobHasFinished; }
                                if(finishedAudio && partialAudioFile.existsAsFile() && partialAudioFile.getSize()>44)
                                    partialAudioFile.moveFileTo(audioFile);
                            }
                        }
                        if(audioFile.existsAsFile() && audioFile.getSize()>44) {
                            juce::AudioFormatManager audioFormats; audioFormats.registerBasicFormats();
                            std::unique_ptr<juce::AudioFormatReader> audioReader(audioFormats.createReaderFor(audioFile));
                            if(audioReader && audioReader->lengthInSamples>0) {
                                const int channels=juce::jlimit(1,2,(int)audioReader->numChannels);
                                const int samples=(int)juce::jmin((juce::int64)std::numeric_limits<int>::max(),audioReader->lengthInSamples);
                                prepared.audio=std::make_shared<juce::AudioBuffer<float>>(channels,samples);
                                if(audioReader->read(prepared.audio.get(),0,samples,0,true,channels>1)) {
                                    prepared.audioSampleRate=audioReader->sampleRate;
                                } else prepared.audio.reset();
                            }
                        }
                        completeFlag.replaceWithText("ready");
                        success = true;
                        message = noteName + " : " + juce::String(markerStart, 3)
                                + juce::String::fromUTF8(u8" s \u2192 ") + juce::String(markerStart + clipDuration, 3)
                                + juce::String::fromUTF8(u8" s pr\u00e9charg\u00e9es. ") + juce::String((int) prepared.frames.size())
                                + " images et " + (prepared.audio ? "audio" : "aucun son")
                                + " en RAM.";
                    }
                    else
                    {
                        message = "Les images du clip " + noteName + juce::String::fromUTF8(u8" n'ont pas pu \u00eatre d\u00e9cod\u00e9es.");
                    }
                }
            }
        }

        if (feedback)
        {
            const juce::ScopedLock sl(feedback->lock);
            feedback->running = false;
            feedback->progress = success ? 1.0 : 0.0;
            feedback->message = message;
        }

        if (callback && !shouldExit())
        {
            auto finished = std::move(callback);
            juce::MessageManager::callAsync(
                [finished = std::move(finished),
                 note = noteIndex,
                 clip = std::move(prepared),
                 result = message,
                 ok = success]() mutable
                {
                    finished(note, std::move(clip), result, ok);
                });
        }
        return jobHasFinished;
    }

private:
    static constexpr int FramesPerSecond = 24;
    juce::File source;
    int noteIndex = 0;
    double markerStart = 0.0;
    double clipDuration = 2.0;
    std::shared_ptr<ClipPreloadFeedback> feedback;
    std::function<void(int, PreparedClip, juce::String, bool)> callback;
};




class RiffSynthSound final : public juce::SynthesiserSound
{
public:
    bool appliesToNote(int) override { return true; }
    bool appliesToChannel(int) override { return true; }
};

class RiffSynthVoice final : public juce::SynthesiserVoice
{
public:
    bool canPlaySound(juce::SynthesiserSound* sound) override
    {
        return dynamic_cast<RiffSynthSound*>(sound) != nullptr;
    }
    void setCurrentPlaybackSampleRate(double rate) override
    {
        juce::SynthesiserVoice::setCurrentPlaybackSampleRate(rate);
        sampleRate = juce::jmax(1.0, rate);
        adsr.setSampleRate(sampleRate);
    }
    void startNote(int midiNote, float velocity, juce::SynthesiserSound*, int) override
    {
        const double frequency = juce::MidiMessage::getMidiNoteInHertz(midiNote);
        phase = 0.0;
        phaseIncrement = juce::MathConstants<double>::twoPi * frequency / sampleRate;
        level = velocity * 0.22f;
        juce::ADSR::Parameters p;
        p.attack = 0.008f; p.decay = 0.08f; p.sustain = 0.72f; p.release = 0.10f;
        adsr.setParameters(p);
        adsr.noteOn();
    }
    void stopNote(float, bool allowTailOff) override
    {
        if (allowTailOff) adsr.noteOff();
        else { adsr.reset(); clearCurrentNote(); }
    }
    void pitchWheelMoved(int) override {}
    void controllerMoved(int, int) override {}
    void renderNextBlock(juce::AudioBuffer<float>& output, int start, int count) override
    {
        if (!isVoiceActive()) return;
        for (int i = 0; i < count; ++i)
        {
            const float envelope = adsr.getNextSample();
            const float sample = (float)std::sin(phase) * level * envelope;
            phase += phaseIncrement;
            if (phase >= juce::MathConstants<double>::twoPi)
                phase -= juce::MathConstants<double>::twoPi;
            for (int channel = 0; channel < output.getNumChannels(); ++channel)
                output.addSample(channel, start + i, sample * (channel == 0 ? 0.92f : 0.82f));
            if (!adsr.isActive()) { clearCurrentNote(); break; }
        }
    }
private:
    juce::ADSR adsr;
    double sampleRate = 44100.0, phase = 0.0, phaseIncrement = 0.0;
    float level = 0.0f;
};

class RiffSequencerAudioSource final : public juce::AudioSource
{
public:
    explicit RiffSequencerAudioSource(std::shared_ptr<VideoState> s) : state(std::move(s)) {}
    void prepareToPlay(int, double rate) override
    {
        sampleRate = juce::jmax(8000.0, rate);
        samplePosition = 0; nextStepSample = 0.0; stepIndex = 0;
        pendingReleases.clear(); wasPlaying = false;
        lastResetCounter = state->riffResetCounter.load();
    }
    void releaseResources() override
    {
        pendingReleases.clear(); wasPlaying = false;
    }
    void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) override
    {
        if (info.buffer == nullptr || info.numSamples <= 0) return;
        info.clearActiveBufferRegion();
        const bool transportPlaying = state->riffPlaying.load();
        const bool shouldPlay = transportPlaying && !state->riffPaused.load();
        const int resetCounter = state->riffResetCounter.load();
        if (transportPlaying && !shouldPlay) return;
        if (!transportPlaying)
        {
            wasPlaying = false; samplePosition = 0; nextStepSample = 0.0;
            stepIndex = 0; state->arrangementPositionStep.store(0); pendingReleases.clear();
            return;
        }
        if (!wasPlaying || resetCounter != lastResetCounter)
        {
            samplePosition = 0; nextStepSample = 0.0;
            const int loopStart = state->arrangementLoopEnabled.load()
                ? juce::jlimit(0,15,state->arrangementLoopStart.load()) : 0;
            stepIndex = loopStart * 16;
            state->arrangementPositionStep.store(stepIndex);
            pendingReleases.clear(); lastResetCounter = resetCounter; wasPlaying = true;
        }

        const juce::int64 blockStart = samplePosition;
        const juce::int64 blockEnd = blockStart + info.numSamples;
        std::function<void()> notify;
        {
            const juce::ScopedLock sl(state->lock);
            for (auto it = pendingReleases.begin(); it != pendingReleases.end();)
            {
                if (it->first < blockEnd)
                {
                    state->pendingNoteOffs.push_back(it->second);
                    while (state->pendingNoteOffs.size() > 128) state->pendingNoteOffs.pop_front();
                    it = pendingReleases.erase(it);
                    notify = state->dispatchPlayback;
                }
                else ++it;
            }
        }

        const int bpm = juce::jlimit(40, 240, state->riffBpm.load());
        const double stepSamples = sampleRate * 60.0 / (double)bpm / 4.0;
        const int noteCount = juce::jlimit(1, MaxNotes, state->octaveCount * PitchCount);
        while (nextStepSample < (double)blockEnd)
        {
            const juce::int64 eventSample = (juce::int64)std::llround(nextStepSample);
            const int offset = (int)juce::jlimit<juce::int64>(0, info.numSamples - 1, eventSample - blockStart);
            if (state->arrangementLoopEnabled.load()) {
                const int loopEnd = juce::jlimit(1,16,state->arrangementLoopEnd.load());
                const int loopStart = juce::jlimit(0,loopEnd-1,state->arrangementLoopStart.load());
                if (stepIndex >= loopEnd * 16) stepIndex = loopStart * 16;
            }
            const int arrangementBar = stepIndex / 16;
            const int riffStep = stepIndex % 16;
            state->arrangementPositionStep.store(stepIndex);
            bool arrangementHasBlocks = false;
            for (int t=0;t<4;++t) for(int b=0;b<16;++b)
                arrangementHasBlocks = arrangementHasBlocks || state->arrangementBlocks[(size_t)t][(size_t)b].load();
            for (int noteIndex = 0; noteIndex < noteCount; ++noteIndex)
            {
                for (int track=0; track<4; ++track)
                {
                    if (state->trackMuted[(size_t)track].load()) continue;
                    if (arrangementHasBlocks && !state->arrangementBlocks[(size_t)track][(size_t)arrangementBar].load()) continue;
                    const size_t cellIndex = (size_t)(riffStep * MaxNotes + noteIndex);
                    if (state->riffSteps[(size_t)track][cellIndex].load() == 0) continue;
                    {
                        const juce::ScopedLock sl(state->lock);
                        if (!state->markers[(size_t)noteIndex].empty())
                        {
                            state->pendingTriggers.push_back(noteIndex);
                            while (state->pendingTriggers.size() > 128) state->pendingTriggers.pop_front();
                            notify = state->dispatchPlayback;
                        }
                    }
                    const int length = juce::jlimit(1, 16, state->riffLengths[(size_t)track][cellIndex].load());
                    const juce::int64 offSample = eventSample + (juce::int64)std::llround(stepSamples * length);
                    pendingReleases.erase(std::remove_if(pendingReleases.begin(), pendingReleases.end(),
                        [noteIndex](const auto& pending) { return pending.second == noteIndex; }), pendingReleases.end());
                    pendingReleases.emplace_back(offSample, noteIndex);
                }
            }
            stepIndex = (stepIndex + 1) % 256;
            nextStepSample += stepSamples;
        }
        if (notify) notify();
        samplePosition = blockEnd;
    }
private:
    std::shared_ptr<VideoState> state;
    double sampleRate = 44100.0, nextStepSample = 0.0;
    juce::int64 samplePosition = 0;
    int stepIndex = 0, lastResetCounter = 0;
    bool wasPlaying = false;
    std::vector<std::pair<juce::int64, int>> pendingReleases;
};

class AudioEffectsSource final : public juce::AudioSource {
public:
 explicit AudioEffectsSource(std::shared_ptr<VideoState> s):state(std::move(s)){}
 void setSource(juce::AudioSource* source){input=source;}
 void prepareToPlay(int block,double rate) override {
  sampleRate=juce::jmax(8000.0,rate);const int cap=juce::jmax(1,juce::roundToInt(sampleRate*64.0));for(auto& b:loopBuffers)b.setSize(2,cap,false,true,true);
  loopMode=0;activeLoopBuffer=0;backupLoopBuffer=1;loopWritePosition=loopPlayPosition=loopLength=0;undoAvailable=false;state->looperMode.store(0);state->looperLengthSamples.store(0);state->looperUndoAvailable.store(false);
  if(input)input->prepareToPlay(block,rate);
  juce::Reverb::Parameters p;p.roomSize=.55f;p.damping=.35f;p.wetLevel=0;p.dryLevel=1;p.width=1;p.freezeMode=0;
  reverb.setParameters(p);reverb.reset();phase=0;currentGate=0;lfoPhase=0.0;delayWrite=0;
  const size_t capacity=(size_t)juce::jmax(4096,juce::roundToInt(sampleRate*1.25));
  for(auto& channel:delayBuffer)channel.assign(capacity,0.0f);
 }
 void releaseResources() override {if(input)input->releaseResources();reverb.reset();for(auto& channel:delayBuffer)std::fill(channel.begin(),channel.end(),0.0f);delayWrite=0;}
 void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) override {
  if(!input)info.clearActiveBufferRegion();else input->getNextAudioBlock(info);auto* b=info.buffer;
  if(!b||info.numSamples<=0||b->getNumChannels()==0)return;if(!input){processSoftwareLooper(*b,info);return;}
  const float master=juce::jlimit(0.0f,2.0f,state->masterVolume.load());
  const float reverbWet=juce::jlimit(0.0f,1.0f,state->reverbAmount.load());
  const float size=juce::jlimit(0.0f,1.0f,state->reverbSize.load());
  const float amount=juce::jlimit(0.0f,1.0f,state->stutterAmount.load());
  const bool useReverb=state->reverbEnabled.load() && reverbWet>0.0001f;
  const bool useDelay=state->delayEnabled.load();
  const bool useChorus=state->chorusEnabled.load();
  const bool useFlanger=state->flangerEnabled.load();
  const float delayMix=useDelay?juce::jlimit(0.0f,1.0f,state->delayAmount.load()):0.0f;
  const float chorusMix=useChorus?juce::jlimit(0.0f,1.0f,state->chorusAmount.load()):0.0f;
  const float flangerMix=useFlanger?juce::jlimit(0.0f,1.0f,state->flangerAmount.load()):0.0f;
  const int room=juce::jlimit(0,2,state->reverbStyle.load());
  const double bpm=juce::jlimit(40.0,240.0,(double)state->bpm.load());
  const int div=juce::jlimit(1,16,state->beatDivision.load());
  const int step=juce::jmax(1,juce::roundToInt(sampleRate*60.0/bpm/div));
  const int channels=b->getNumChannels();
  const size_t capacity=delayBuffer[0].size();
  auto readDelay=[this,capacity](int channel,double samples)->float {
   const double position=(double)delayWrite-samples+(double)capacity;
   const double wrapped=std::fmod(position,(double)capacity);
   const size_t index=(size_t)wrapped;
   const size_t next=(index+1)%capacity;
   const float fraction=(float)(wrapped-(double)index);
   return delayBuffer[(size_t)channel][index]*(1.0f-fraction)+delayBuffer[(size_t)channel][next]*fraction;
  };
  for(int i=0;i<info.numSamples;++i) {
   phase=(phase+1)%step;
   currentGate+=(amount-currentGate)*.004f;
   const float open=((float)phase/(float)step<.52f)?1.0f:0.0f;
   const float gateGain=1.0f-currentGate*(1.0f-open);
   const double lfo=std::sin(lfoPhase);
   const double chorusDelay=juce::jlimit(2.0,sampleRate*.08,(double)sampleRate*(.022+.008*lfo));
   const double flangeDelay=juce::jlimit(1.0,sampleRate*.02,(double)sampleRate*(.0035+.0025*lfo));
   float dry[2]{0.0f,0.0f};
   float delayed[2]{0.0f,0.0f};
   float chorus[2]{0.0f,0.0f};
   float flange[2]{0.0f,0.0f};
   for(int ch=0;ch<juce::jmin(2,channels);++ch) {
    dry[ch]=b->getSample(ch,info.startSample+i)*gateGain;
    if(capacity>0) {
     delayed[ch]=readDelay(ch,sampleRate*.34);
     chorus[ch]=readDelay(ch,chorusDelay);
     flange[ch]=readDelay(ch,flangeDelay);
    }
   }
   for(int ch=0;ch<juce::jmin(2,channels);++ch) {
    float out=dry[ch];
    out=out*(1.0f-delayMix*.45f)+delayed[ch]*delayMix*.72f;
    out=out*(1.0f-chorusMix*.35f)+chorus[ch]*chorusMix*.55f;
    out=out*(1.0f-flangerMix*.35f)+flange[ch]*flangerMix*.55f;
    b->setSample(ch,info.startSample+i,out);
    if(capacity>0)delayBuffer[(size_t)ch][delayWrite]=dry[ch]+delayed[ch]*.28f;
   }
   for(int ch=2;ch<channels;++ch)b->setSample(ch,info.startSample+i,b->getSample(ch,info.startSample+i)*gateGain);
   if(capacity>0)delayWrite=(delayWrite+1)%capacity;
   lfoPhase+=2.0*juce::MathConstants<double>::pi*0.23/sampleRate;
   if(lfoPhase>=2.0*juce::MathConstants<double>::pi)lfoPhase-=2.0*juce::MathConstants<double>::pi;
  }
  if(channels>=2 && useReverb) {
   juce::Reverb::Parameters p;
   p.roomSize=room==0?.28f+size*.28f:room==1?.55f+size*.35f:.78f+size*.20f;
   p.damping=room==0?.62f:room==1?.38f:.22f;p.wetLevel=reverbWet*.65f;p.dryLevel=1.0f-reverbWet*.25f;p.width=1;p.freezeMode=0;
   reverb.setParameters(p);
   reverb.processStereo(b->getWritePointer(0,info.startSample),b->getWritePointer(1,info.startSample),info.numSamples);
  }
  if(master!=1.0f)b->applyGain(info.startSample,info.numSamples,master);processSoftwareLooper(*b,info);
 }
private:
 void processSoftwareLooper(juce::AudioBuffer<float>& b,const juce::AudioSourceChannelInfo& info){
  int cmd=state->looperCommand.exchange(0);if(cmd==1){activeLoopBuffer=1-activeLoopBuffer;loopMode=1;loopWritePosition=loopPlayPosition=loopLength=0;undoAvailable=false;}else if(cmd==2){if(loopLength>0){loopMode=2;loopPlayPosition=0;}}else if(cmd==3){if(loopLength>0){backupLoopBuffer=activeLoopBuffer;activeLoopBuffer=1-activeLoopBuffer;loopMode=3;loopPlayPosition=0;}}else if(cmd==4){if(loopMode==1){loopLength=loopWritePosition;state->looperLengthSamples.store(loopLength);}loopMode=0;}else if(cmd==5){loopMode=0;loopLength=loopWritePosition=loopPlayPosition=0;undoAvailable=false;state->looperLengthSamples.store(0);}else if(cmd==6){if(undoAvailable)activeLoopBuffer=backupLoopBuffer;undoAvailable=false;loopMode=0;}
  const int cap=loopBuffers[0].getNumSamples(),chs=b.getNumChannels();if(cap<=0)return;const int target=state->looperTargetSamples.load(),limit=target>0?juce::jmin(cap,target):cap;
  for(int i=0;i<info.numSamples;++i){const int at=info.startSample+i;if(loopMode==1&&loopWritePosition<limit){for(int c=0;c<2;++c)loopBuffers[(size_t)activeLoopBuffer].setSample(c,loopWritePosition,b.getSample(juce::jmin(c,chs-1),at));if(++loopWritePosition>=limit){loopLength=limit;loopMode=0;state->looperLengthSamples.store(loopLength);}}else if((loopMode==2||loopMode==3)&&loopLength>0){int p=loopPlayPosition;for(int c=0;c<chs;++c){int lc=juce::jmin(c,1);float old=loopBuffers[(size_t)(loopMode==3?backupLoopBuffer:activeLoopBuffer)].getSample(lc,p);if(loopMode==3)loopBuffers[(size_t)activeLoopBuffer].setSample(lc,p,b.getSample(c,at)+old);b.addSample(c,at,old);}if(++loopPlayPosition>=loopLength)loopPlayPosition=0;state->looperPositionSamples.store(loopPlayPosition);}
   if(state->looperMetronomeEnabled.load()){int bpm=juce::jlimit(40,240,juce::roundToInt(state->looperBpm.load()));int beat=juce::jmax(1,juce::roundToInt(sampleRate*60.0/bpm));if(metronomeSamplePosition>=beat){metronomeSamplePosition=0;metronomeBeatInBar=(metronomeBeatInBar+1)%4;}int tick=juce::jmax(1,juce::roundToInt(sampleRate*.035));if(metronomeSamplePosition<tick){float freq=metronomeBeatInBar==0?1550.0f:1050.0f;float env=1.0f-(float)metronomeSamplePosition/(float)tick;float click=std::sin(2.0f*juce::MathConstants<float>::pi*freq*(float)metronomeSamplePosition/(float)sampleRate)*env*.16f;for(int c=0;c<chs;++c)b.addSample(c,at,click);}++metronomeSamplePosition;}else{metronomeSamplePosition=0;metronomeBeatInBar=0;}
  }state->looperMode.store(loopMode);state->looperUndoAvailable.store(undoAvailable);
 }std::shared_ptr<VideoState> state;juce::AudioSource* input=nullptr;juce::Reverb reverb;std::array<juce::AudioBuffer<float>,2> loopBuffers;
 int loopMode=0,activeLoopBuffer=0,backupLoopBuffer=1,loopWritePosition=0,loopPlayPosition=0,loopLength=0;bool undoAvailable=false;int metronomeSamplePosition=0,metronomeBeatInBar=0;
 double sampleRate=44100.0,lfoPhase=0.0;int phase=0;float currentGate=0.0f;std::array<std::vector<float>,2> delayBuffer;size_t delayWrite=0;
};
class VideoOutputView final : public juce::Component,
                                  private juce::Timer,
                                  private juce::AsyncUpdater
{
public:
    explicit VideoOutputView(std::shared_ptr<VideoState> s)
        : state(std::move(s)), clipPlayer(state)
    {
        addAndMakeVisible(sourceVideo);
        addAndMakeVisible(clipPlayer);
        audioDeviceManager.initialise(0,2,nullptr,true);
        // Keep the player and its IPC stream at 44.1 kHz, matching the
        // audio files prepared by FFmpeg. The router reads this actual rate
        // from the stream header and configures its output to match.
        juce::AudioDeviceManager::AudioDeviceSetup audioSetup;
        audioDeviceManager.getAudioDeviceSetup(audioSetup);
        audioSetup.sampleRate = 44100.0;
        audioDeviceManager.setAudioDeviceSetup(audioSetup, true);

        audioMixer.addInputSource(&audioClipSource, false);
        audioMixer.addInputSource(&timelineAudioSource, false);
        audioMixer.addInputSource(&riffAudioSource, false);
        effectsSource.setSource(&audioMixer);
        // The effects stage is inserted after the two audio sources and before the device output.
        audioSourcePlayer.setSource(&effectsSource);
        audioDeviceManager.addAudioCallback(&audioSourcePlayer);
        clipPlayer.setVisible(false);
        juce::Component::SafePointer<VideoOutputView> safe(this);
        {
            const juce::ScopedLock sl(state->lock);
            state->dispatchPlayback = [safe]()
            {
                if (safe)
                    safe->triggerAsyncUpdate();
            };
        }
        startTimerHz(30);    }

    ~VideoOutputView() override
    {
        cancelPendingUpdate();
        sourceVideo.stop();
        sourceVideo.unload();
        for(auto& track:additionalVideoTracks)track.player->stop();
         audioDeviceManager.removeAudioCallback(&audioSourcePlayer);
        audioSourcePlayer.setSource(nullptr);
        audioMixer.removeAllInputs();
        riffAudioSource.releaseResources();
        effectsSource.releaseResources();
        timelineAudioSource.releaseResources();

        audioDeviceManager.closeAudioDevice();
        const juce::ScopedLock sl(state->lock);
        state->dispatchPlayback = {};
    }

    void resized() override {
        const auto area=getLocalBounds();clipPlayer.setBounds(area);const int count=videoTrackCount();
        if(markerEditorMode){for(int i=0;i<count;++i)if(auto* p=videoPlayerAt(i)){const bool chosen=i==state->selectedMidiVideoTrack.load();p->setVisible(chosen);p->setBounds(chosen?area:juce::Rectangle<int>());p->setOutputVisible(chosen);}return;}
        const int columns=count<=1?1:2,rows=count<=2?1:2;
        for(int i=0;i<count;++i)if(auto* p=videoPlayerAt(i)){int col=i%columns,row=i/columns;int x1=col*area.getWidth()/columns,x2=(col+1)*area.getWidth()/columns,y1=row*area.getHeight()/rows,y2=(row+1)*area.getHeight()/rows;p->setBounds(x1,y1,x2-x1,y2-y1);p->setOutputVisible(true);p->setVisible(true);}
    }
    void setMarkerEditorMode(bool v){markerEditorMode=v;resized();}
    void setSelectedVideoTrack(int i){const int selected=juce::jlimit(0,juce::jmax(0,videoTrackCount()-1),i);state->selectedMidiVideoTrack.store(selected);if(markerEditorMode){for(int track=0;track<videoTrackCount();++track)if(auto* player=videoPlayerAt(track)){const bool chosen=track==selected;if(!chosen)player->pause();player->setVisible(chosen);player->setOutputVisible(chosen);}}resized();}
    void playSelectedVideo(){const int selected=juce::jlimit(0,videoTrackCount()-1,state->selectedMidiVideoTrack.load());if(auto* p=videoPlayerAt(selected)){clipPlayer.stop();audioClipSource.stop();timelineAudioSource.stop();clipMode=false;clipPlayer.setVisible(false);for(int i=0;i<videoTrackCount();++i)if(auto* other=videoPlayerAt(i)){if(i!=selected)other->pause();other->setVisible(i==selected || !markerEditorMode);other->setOutputVisible(true);}p->setVisible(true);p->setOutputVisible(true);p->play();}}
    void pauseSelectedVideo(){if(auto* p=videoPlayerAt(state->selectedMidiVideoTrack.load()))p->pause();timelineAudioSource.stop();}
    void stopSelectedVideo(){if(auto* p=videoPlayerAt(state->selectedMidiVideoTrack.load()))p->stop();timelineAudioSource.stop();}
    void seekSelectedVideo(double t){if(auto* p=videoPlayerAt(state->selectedMidiVideoTrack.load()))p->setPlayPosition(juce::jmax(0.0,t));}
    double selectedVideoPosition()const{if(auto* p=videoPlayerAt(state->selectedMidiVideoTrack.load()))return p->getPlayPosition();return 0.0;}
    double selectedVideoDuration()const{if(auto* p=videoPlayerAt(state->selectedMidiVideoTrack.load()))return p->getVideoDuration();return 0.0;}
    bool selectedVideoIsPlaying()const{if(auto* p=videoPlayerAt(state->selectedMidiVideoTrack.load()))return p->isPlaying();return false;}

    juce::String play()
    {
        syncFile();if (!loadedFile.existsAsFile() && additionalVideoTracks.empty())
            return juce::String::fromUTF8(u8"Aucune vid\u00e9o charg\u00e9e.");
        const int selected=juce::jlimit(0,videoTrackCount()-1,state->selectedMidiVideoTrack.load());
        if(auto* player=videoPlayerAt(selected);player && !player->isAvailable())return player->errorMessage();

        playSelectedVideo();
        clipMode = false;
        if(auto* selected=videoPlayerAt(juce::jlimit(0,videoTrackCount()-1,state->selectedMidiVideoTrack.load())))return selected->playbackDiagnostic();
        return juce::String::fromUTF8(u8"Aucune vidéo sélectionnée.");
    }

    void pause()
    {
        if(clipMode){clipPlayer.pause();audioClipSource.pause();}
        else pauseSelectedVideo();
    }
    void stop()
    {
        stopSelectedVideo();clipPlayer.stop();audioClipSource.stop();
    }
    bool addVideoTrack(const juce::File& file){
        syncFile();
        if(!file.existsAsFile() || videoTrackCount()>=4)return false;
        if(!loadedFile.existsAsFile()){
            {const juce::ScopedLock sl(state->lock);state->file=file;}
            syncFile();
            sourceVideo.play();
            return sourceVideo.isAvailable();
        }
        VideoTrackSlot slot;slot.id=file.getFullPathName();slot.file=file;slot.player=std::make_unique<vlcplayer::VideoView>();
        if(!slot.player->isAvailable()||!slot.player->load(file))return false;
        addAndMakeVisible(*slot.player);slot.player->setOutputVisible(true);slot.player->play();
        additionalVideoTracks.push_back(std::move(slot));resized();return true;
    }
    juce::StringArray getAdditionalVideoTrackPaths() const { juce::StringArray paths; for(const auto& track:additionalVideoTracks)paths.add(track.file.getFullPathName()); return paths; }
    void clearAdditionalVideoTracks(){ for(auto& track:additionalVideoTracks){track.player->stop();removeChildComponent(track.player.get());} additionalVideoTracks.clear();arrangementVideoPlaying.fill(false);resized(); }
    void clearPrimaryVideo(){sourceVideo.stop();sourceVideo.unload();loadedFile={};loadSucceeded=false;}
    int videoTrackCount()const{return 1+(int)additionalVideoTracks.size();}

    void panic()
    {
        sourceVideo.stop();for(auto& track:additionalVideoTracks)track.player->stop();
        clipPlayer.stop();
        audioClipSource.stop();
        timelineAudioSource.stop();
        previewEndMs=0;
        clipMode=false;
        for(int i=0;i<videoTrackCount();++i)if(auto* player=videoPlayerAt(i)){player->setPlayPosition(0.0);player->setVisible(!markerEditorMode && i==0);}
    }

    bool isPlaying() const
    {
        if(clipMode)return clipPlayer.isPlaying();
        if(auto* player=videoPlayerAt(state->selectedMidiVideoTrack.load()))return player->isPlaying();
        return false;
    }

    void seek(double seconds)
    {
        syncFile();
        clipPlayer.stop();
        audioClipSource.stop();
        clipPlayer.setVisible(false);
        clipMode = false;
        if(auto* player=videoPlayerAt(state->selectedMidiVideoTrack.load())){player->setVisible(true);player->setOutputVisible(true);player->setPlayPosition(juce::jmax(0.0,seconds));}

    }

    double position() const
    {
        if(clipMode)return clipPlayer.position();if(auto* player=videoPlayerAt(state->selectedMidiVideoTrack.load()))return player->getPlayPosition();return 0.0;
    }

    double duration() const
    {
        if(auto* player=videoPlayerAt(state->selectedMidiVideoTrack.load()))return player->getVideoDuration();return 0.0;
    }

    juce::String diagnostic() const
    {
        if (clipMode)
            return clipPlayer.isPlaying() ? juce::String::fromUTF8(u8"Clip MIDI en lecture (images en m\u00e9moire).")
                                          : juce::String::fromUTF8(u8"Clip MIDI pr\u00eat.");
        if(auto* player=videoPlayerAt(state->selectedMidiVideoTrack.load()))return player->playbackDiagnostic();
        return juce::String::fromUTF8(u8"Aucune vidéo sélectionnée.");
    }

     void setPreparedClip(int track, int noteIndex, PreparedClip clip, double clipSeconds)
    {
        clipPlayer.setClip(track, noteIndex, std::move(clip), clipSeconds);
    }

    void clearPreparedClip(int track, int noteIndex)
    {
        clipPlayer.clearClip(track, noteIndex);
    }

    bool triggerClip(int track, int pitchClass)
    {
        syncFile();

        // Do not hide the working VLC source view unless the requested MIDI clip
        // is actually prepared and can start. This also makes missing clips harmless.
        if (!clipPlayer.trigger(track, pitchClass))
            return false;
        audioClipSource.setClip(track, pitchClass, clipPlayer.audioForClip(track, pitchClass),clipPlayer.audioRateForClip(track, pitchClass));

        for(int i=0;i<videoTrackCount();++i)if(auto* player=videoPlayerAt(i)){
            player->pause();
            player->setVisible(false);
            player->setOutputVisible(false);
        }
        clipPlayer.setVisible(true);
        clipMode = true;
        return true;
    }

    void clearPreparedClips()
    {
        clipPlayer.setClips({}, 3.0);
        audioClipSource.stop();
    }
    bool setTimelineAudioFile(const juce::File& file) { return timelineAudioSource.setFile(file); }
    void previewTimelineAudio(double seconds) { timelineAudioSource.seekAndPlay(seconds); }
    void stopTimelineAudio() { timelineAudioSource.stop(); }
    void setOutputMuted(bool muted)
    {

        audioClipSource.setMuted(muted);
        timelineAudioSource.setMuted(muted);
    }    void setPreviewDuration(double seconds) { clipPreviewDuration = juce::jlimit(0.2, 8.0, seconds); }

    juce::StringArray availableAudioOutputs() const {
        juce::StringArray names;
        if (auto* type = audioDeviceManager.getCurrentDeviceTypeObject())
            names = type->getDeviceNames(false);
        return names;
    }

    juce::String currentAudioOutput() const {
        if (auto* device = audioDeviceManager.getCurrentAudioDevice())
            return device->getName();
        return {};
    }

    juce::String selectAudioOutput(const juce::String& name) {
        juce::AudioDeviceManager::AudioDeviceSetup setup;
        audioDeviceManager.getAudioDeviceSetup(setup);
        setup.outputDeviceName = name;
        return audioDeviceManager.setAudioDeviceSetup(setup, true);
    }

    void configureAudio() {
        juce::DialogWindow::LaunchOptions options;
        options.dialogTitle="Sortie audio active : " + currentAudioOutput();
        options.dialogBackgroundColour=juce::Colour(0xff050705);
        options.escapeKeyTriggersCloseButton=true;
        options.useNativeTitleBar=true;
        options.resizable=false;
        options.content.setOwned(new juce::AudioDeviceSelectorComponent(audioDeviceManager,0,0,1,2,false,false,true,true));
        options.content->setSize(520,420);
        options.launchAsync();
    }

private:
    void syncFile()
    {
        juce::File file;
        {
            const juce::ScopedLock sl(state->lock);
            file = state->file;
        }

        if (file != loadedFile)
        {
            sourceVideo.stop();

            sourceVideo.unload();
            loadedFile = file;
            if (loadedFile.existsAsFile())
                loadSucceeded = sourceVideo.load(loadedFile);
            else
                loadSucceeded = false;
            sourceVideo.setVisible(true);
            sourceVideo.setOutputVisible(true);
            clipPlayer.setVisible(false);
            clipMode = false;
        }
    }

    void timerCallback() override
    {
        syncFile();
        updateArrangementVideoPlayback();
        if(previewEndMs!=0 && juce::Time::getMillisecondCounter()>=previewEndMs) {
            if(auto* preview=videoPlayerAt(lastPreviewTrack))preview->pause();
            previewEndMs=0;
        }
    }
    void updateArrangementVideoPlayback()
    {
        const bool transportPlaying=state->riffPlaying.load();
        const bool transportPaused=state->riffPaused.load();
        if(!transportPlaying) {
            if(arrangementPlaybackWasActive) {
                sourceVideo.stop();
                for(auto& track:additionalVideoTracks)track.player->stop();
                arrangementVideoPlaying.fill(false);
                arrangementPlaybackWasActive=false;
                arrangementTransportPaused=false;
                lastArrangementBar=-1;
            }
            return;
        }
        if(transportPaused) {
            if(arrangementPlaybackWasActive && !arrangementTransportPaused) {
                if(arrangementVideoPlaying[0])sourceVideo.pause();
                for(size_t i=0;i<additionalVideoTracks.size() && i<3;++i)
                    if(arrangementVideoPlaying[i+1])additionalVideoTracks[i].player->pause();
                arrangementTransportPaused=true;
            }
            return;
        }
        if(!arrangementPlaybackWasActive) {
            sourceVideo.stop();
            for(auto& track:additionalVideoTracks)track.player->stop();
            arrangementVideoPlaying.fill(false);
            arrangementPlaybackWasActive=true;
            lastArrangementBar=-1;
        } else if(arrangementTransportPaused) {
            if(arrangementVideoPlaying[0])sourceVideo.play();
            for(size_t i=0;i<additionalVideoTracks.size() && i<3;++i)
                if(arrangementVideoPlaying[i+1])additionalVideoTracks[i].player->play();
            arrangementTransportPaused=false;
        }
        const int step=juce::jlimit(0,255,state->arrangementPositionStep.load());
        const int bar=step/16;
        if(bar==lastArrangementBar)return;
        lastArrangementBar=bar;
        for(int trackIndex=0;trackIndex<4;++trackIndex) {
            vlcplayer::VideoView* player=nullptr;
            if(trackIndex==0)player=&sourceVideo;
            else if((size_t)(trackIndex-1)<additionalVideoTracks.size())player=additionalVideoTracks[(size_t)(trackIndex-1)].player.get();
            const bool wanted=player!=nullptr &&
                state->arrangementBlocks[(size_t)trackIndex][(size_t)bar].load() &&
                !state->trackMuted[(size_t)trackIndex].load();
            if(player) {
                if(wanted && !arrangementVideoPlaying[(size_t)trackIndex]) {
                    player->setPlayPosition(0.0);
                    player->play();
                } else if(!wanted && arrangementVideoPlaying[(size_t)trackIndex]) {
                    player->stop();
                }
            }
            arrangementVideoPlaying[(size_t)trackIndex]=wanted;
        }
    }

    void previewMarker(double seconds) { previewMarkerOnTrack(state->selectedMidiVideoTrack.load(),seconds); }
    void previewMarkerOnTrack(int track,double seconds) {
        auto* p=videoPlayerAt(track);if(!p||!p->isAvailable())return;clipPlayer.stop();audioClipSource.stop();clipPlayer.setVisible(false);clipMode=false;if(!markerEditorMode)resized();
        for(int i=0;i<videoTrackCount();++i)if(auto* other=videoPlayerAt(i)){if(other!=p)other->pause();if(markerEditorMode)other->setVisible(other==p);}
        lastPreviewTrack=track;p->setVisible(true);p->setOutputVisible(true);p->setPlayPosition(juce::jmax(0.0,seconds));p->play();previewEndMs=juce::Time::getMillisecondCounter()+(juce::uint32)juce::roundToInt(clipPreviewDuration*1000.0);
    }
    void handleAsyncUpdate() override
    {
        std::deque<int> triggers, releases;
        bool fadeVideo = false, fadeAudio = false;
        int videoFadeDuration = 300, audioFadeDuration = 300;
        {
            const juce::ScopedLock sl(state->lock);
            triggers.swap(state->pendingTriggers);
            releases.swap(state->pendingNoteOffs);
            fadeVideo = state->fadeVideoOnNoteOff;
            videoFadeDuration = state->fadeVideoDurationMs;
            fadeAudio = state->fadeAudioOnNoteOff;
            audioFadeDuration = state->fadeAudioDurationMs;
        }
        for (int encoded : releases) {const int track=encoded/MaxNotes,note=encoded%MaxNotes;clipPlayer.releaseNote(track,note,fadeVideo,videoFadeDuration);audioClipSource.releaseNote(track,note,fadeAudio,audioFadeDuration);}

        // Process every queued MIDI hit in arrival order. AsyncUpdater may coalesce
        // notifications, so using only triggers.back() silently dropped fast notes.
        // The display naturally ends on the newest hit, while each hit is dispatched.
        for (int encoded : triggers) {const int track=juce::jlimit(0,3,encoded/MaxNotes),noteIndex=encoded%MaxNotes;if(track==state->selectedMidiVideoTrack.load()&&triggerClip(track,noteIndex))continue;double marker=-1.0;{const juce::ScopedLock sl(state->lock);const auto& list=state->videoMarkers[(size_t)track][(size_t)noteIndex];if(!list.empty())marker=list.front();}if(marker>=0.0)previewMarkerOnTrack(track,marker);}
    }

    vlcplayer::VideoView* videoPlayerAt(int i)const{if(i==0)return const_cast<vlcplayer::VideoView*>(&sourceVideo);if(i>0&&(size_t)(i-1)<additionalVideoTracks.size())return additionalVideoTracks[(size_t)(i-1)].player.get();return nullptr;}
    std::shared_ptr<VideoState> state;
    vlcplayer::VideoView sourceVideo;
    struct VideoTrackSlot { juce::String id; juce::File file; std::unique_ptr<vlcplayer::VideoView> player; };
    std::vector<VideoTrackSlot> additionalVideoTracks;
    ClipFramePlayer clipPlayer;
    juce::File loadedFile;
    bool loadSucceeded = false;
    bool clipMode = false;
    bool markerEditorMode=false;
    bool arrangementPlaybackWasActive=false;
    bool arrangementTransportPaused=false;
    int lastArrangementBar=-1;
    int lastPreviewTrack=0;
    std::array<bool,4> arrangementVideoPlaying{};
    juce::uint32 previewEndMs=0;
    double clipPreviewDuration=2.0;
    ClipAudioSource audioClipSource;
    TimelineAudioSource timelineAudioSource;
    RiffSequencerAudioSource riffAudioSource{state};
    juce::MixerAudioSource audioMixer;
    AudioEffectsSource effectsSource{state};
     juce::AudioDeviceManager audioDeviceManager;
    juce::AudioSourcePlayer audioSourcePlayer;
};


class RiffGridComponent final : public juce::Component
{
public:
    explicit RiffGridComponent(std::shared_ptr<VideoState> s, int track) : state(std::move(s)), trackIndex(juce::jlimit(0,3,track))
    { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
    std::function<void()> onChanged;
    int requiredHeight() const { return 16 + juce::jlimit(1, MaxNotes, state->octaveCount * PitchCount) * 22; }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xff080b08));
        const int labelWidth = 66, top = 8, bottom = 8;
        const int noteCount = juce::jlimit(1, MaxNotes, state->octaveCount * PitchCount);
        const float cellW = (float)(getWidth() - labelWidth - 8) / 16.0f;
        const float cellH = 22.0f;
        for (int row = 0; row < noteCount; ++row)
        {
            const int noteIndex = noteCount - 1 - row;
            const float y = (float)top + row * cellH;
            g.setColour(juce::Colour(0xffd9e3d8));
            g.setFont(ReadableLookAndFeel::uiFont(12.0f));
            g.drawText(noteLabel(noteIndex), 3, (int)y, labelWidth - 8, (int)cellH, juce::Justification::centredRight);
            for (int step = 0; step < 16; ++step)
            {
                const size_t cellIndex = (size_t)(step * MaxNotes + noteIndex);
                const bool active = state->riffSteps[(size_t)trackIndex][cellIndex].load() != 0;
                const int length = juce::jlimit(1, 16, state->riffLengths[(size_t)trackIndex][cellIndex].load());
                const float x = labelWidth + step * cellW;
                const bool beat = (step % 4) == 0;
                g.setColour(active ? juce::Colour(0xff39ff14) :
                            (beat ? juce::Colour(0xff263326) : juce::Colour(0xff171d17)));
                juce::Rectangle<float> cell(x + 1.0f, y + 1.0f,
                    active ? juce::jmax(cellW - 2.0f, cellW * length - 2.0f) : cellW - 2.0f,
                    cellH - 2.0f);
                g.fillRoundedRectangle(cell, 3.0f);
                g.setColour(juce::Colour(0xff344034));
                g.drawRoundedRectangle(cell, 3.0f, 1.0f);
            }
        }
        g.setColour(juce::Colour(0xff39ff14).withAlpha(0.65f));
        for (int bar = 0; bar <= 4; ++bar)
        {
            const float x = labelWidth + bar * 4.0f * cellW;
            g.drawVerticalLine((int)x, (float)top, (float)(getHeight() - bottom));
        }
    }
    void mouseDown(const juce::MouseEvent& e) override
    {
        const int labelWidth = 66, top = 8;
        const int noteCount = juce::jlimit(1, MaxNotes, state->octaveCount * PitchCount);
        if (e.x < labelWidth || e.x >= getWidth() || e.y < top || e.y >= getHeight() - 8) return;
        const float cellW = (float)(getWidth() - labelWidth - 8) / 16.0f;
        const int step = juce::jlimit(0, 15, (int)((e.x - labelWidth) / cellW));
        const int row = juce::jmax(0, (int)((e.y - top) / 22.0f));
        const int noteIndex = noteCount - 1 - juce::jlimit(0, noteCount - 1, row);
        const size_t cellIndex = (size_t)(step * MaxNotes + noteIndex);
        const bool enable = state->riffSteps[(size_t)trackIndex][cellIndex].load() == 0;
        state->riffSteps[(size_t)trackIndex][cellIndex].store(enable ? 1 : 0);
        if (enable) state->riffLengths[(size_t)trackIndex][cellIndex].store(state->riffNoteLength.load());
        repaint();
        if (onChanged) onChanged();
    }
private:
    std::shared_ptr<VideoState> state;
    int trackIndex=0;
};

class RiffSequencerPanel final : public juce::Component
{
public:
    RiffSequencerPanel(std::shared_ptr<VideoState> s, int track, std::function<void()> changed)
        : state(std::move(s)), trackIndex(juce::jlimit(0,3,track)), grid(state,trackIndex), onChanged(std::move(changed))
    {
        addAndMakeVisible(gridViewport);
        gridViewport.setViewedComponent(&grid, false);
        gridViewport.setScrollBarsShown(true, false);
        addAndMakeVisible(playButton); addAndMakeVisible(stopButton);
        addAndMakeVisible(clearButton); addAndMakeVisible(bpmSlider);
        addAndMakeVisible(bpmLabel); addAndMakeVisible(octaveBox);
        addAndMakeVisible(lengthBox);
        grid.onChanged = [this] { if (onChanged) onChanged(); };
        playButton.setButtonText("Lire");
        stopButton.setButtonText(juce::String::fromUTF8(u8"Arr\u00eater"));
        clearButton.setButtonText("Effacer le motif");
        playButton.onClick = [this] { state->riffPaused.store(false); state->riffResetCounter.fetch_add(1); state->riffPlaying.store(true); };
        stopButton.onClick = [this] { state->riffPaused.store(false); state->riffPlaying.store(false); state->riffResetCounter.fetch_add(1); };
        bpmSlider.setRange(40.0, 240.0, 1.0);
        bpmSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        bpmSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 58, 24);
        bpmSlider.setValue(state->riffBpm.load(), juce::dontSendNotification);
        bpmSlider.onValueChange = [this] { state->riffBpm.store(juce::roundToInt(bpmSlider.getValue())); if (onChanged) onChanged(); };
        bpmLabel.setText("Tempo", juce::dontSendNotification);
        octaveBox.addItemList({"1 octave","2 octaves","3 octaves","4 octaves","5 octaves","6 octaves","7 octaves","8 octaves","9 octaves","10 octaves","11 octaves"}, 1);
        octaveBox.setSelectedId(state->octaveCount, juce::dontSendNotification);
        octaveBox.onChange = [this]
        {
            state->octaveCount = juce::jlimit(1, MaxOctaves, octaveBox.getSelectedId());
            grid.setSize(grid.getWidth(), grid.requiredHeight());
            grid.repaint();
            if (onChanged) onChanged();
        };
        lengthBox.addItem("1/16", 1); lengthBox.addItem("1/8", 2);
        lengthBox.addItem("1/4 (noire)", 4); lengthBox.addItem("1/2 (blanche)", 8);
        lengthBox.addItem("1/1 (ronde)", 16);
        lengthBox.setSelectedId(state->riffNoteLength.load(), juce::dontSendNotification);
        lengthBox.onChange = [this]
        {
            state->riffNoteLength.store(juce::jlimit(1, 16, lengthBox.getSelectedId()));
        };
        clearButton.onClick = [this]
        {
            for (auto& cell : state->riffSteps[(size_t)trackIndex]) cell.store(0);
            grid.repaint(); if (onChanged) onChanged();
        };
        grid.setSize(1000, grid.requiredHeight());
    }
    void syncFromState()
    {
        bpmSlider.setValue(state->riffBpm.load(), juce::dontSendNotification);
        octaveBox.setSelectedId(state->octaveCount, juce::dontSendNotification);
        lengthBox.setSelectedId(state->riffNoteLength.load(), juce::dontSendNotification);
        grid.setSize(grid.getWidth(), grid.requiredHeight());
        grid.repaint();
    }
    void resized() override
    {
        auto area = getLocalBounds().reduced(14);
        auto controls = area.removeFromTop(42);
        playButton.setBounds(controls.removeFromLeft(72)); controls.removeFromLeft(6);
        stopButton.setBounds(controls.removeFromLeft(78)); controls.removeFromLeft(10);
        bpmLabel.setBounds(controls.removeFromLeft(48));
        bpmSlider.setBounds(controls.removeFromLeft(190).reduced(0, 5));
        octaveBox.setBounds(controls.removeFromLeft(112).reduced(2, 5));
        lengthBox.setBounds(controls.removeFromLeft(126).reduced(2, 5));
        clearButton.setBounds(controls.removeFromRight(130));
        area.removeFromTop(8);
        gridViewport.setBounds(area);
        grid.setSize(juce::jmax(1000, area.getWidth()), grid.requiredHeight());
    }
private:
    std::shared_ptr<VideoState> state;
    int trackIndex=0;
    juce::Viewport gridViewport;
    RiffGridComponent grid;
    juce::TextButton playButton, stopButton, clearButton;
    juce::Slider bpmSlider;
    juce::Label bpmLabel;
    juce::ComboBox octaveBox, lengthBox;
    std::function<void()> onChanged;
};

class RiffSequencerWindow final : public juce::DocumentWindow
{
public:
    RiffSequencerWindow(std::shared_ptr<VideoState> state, int track, std::function<void()> changed)
        : juce::DocumentWindow(juce::String::fromUTF8(u8"MIDI Player | S\u00e9quenceur de riffs"), juce::Colour(0xff050705), allButtons)
    {
        setUsingNativeTitleBar(true);
        setResizable(true, true);
        setContentOwned(new RiffSequencerPanel(std::move(state), track, std::move(changed)), true);
        setName("Éditeur de riff | Piste " + juce::String(track+1)); centreWithSize(1040, 460);
    }
    void closeButtonPressed() override { setVisible(false); }
    void syncControls()
    {
        if (auto* panel = dynamic_cast<RiffSequencerPanel*>(getContentComponent()))
            panel->syncFromState();
    }
};

class VideoOutputHost final : public juce::Component {
public:
    void attach(VideoOutputView* view) { if (view) { addAndMakeVisible(*view); resized(); } }
    void detach(VideoOutputView* view) { if (view && view->getParentComponent()==this) removeChildComponent(view); }
    void resized() override { if (getNumChildComponents()>0) getChildComponent(0)->setBounds(getLocalBounds()); }
};

class OutputWindow final : public juce::DocumentWindow {
public:
    explicit OutputWindow(VideoOutputView& sharedView):DocumentWindow("MIDI Player 4.2 | Sortie OBS",juce::Colours::black,allButtons),view(sharedView){
        setUsingNativeTitleBar(true);host=new VideoOutputHost();setContentOwned(host,true);setResizable(true,true);
        getConstrainer()->setFixedAspectRatio(16.0/9.0);setResizeLimits(480,270,1920,1080);centreWithSize(960,540);
    }
    void closeButtonPressed() override {setVisible(false);if(onClose)onClose();}
    void setCloseCallback(std::function<void()> callback){onClose=std::move(callback);}
    void attachVideo(){host->attach(&view);}
    void detachVideo(){host->detach(&view);}
    juce::String playVideo() { return view.play(); }
    void pauseVideo() { view.pause(); }
    void stopVideo() { view.stop(); }
    void panic() { view.panic(); }
    bool isVideoPlaying() const { return view.isPlaying(); }
    void seekVideo(double seconds) { view.seek(seconds); }
    double videoPosition() const { return view.position(); }
    double videoDuration() const { return view.duration(); }
    juce::String videoDiagnostic() const { return view.diagnostic(); }
    void configureAudio() { view.configureAudio(); }
    juce::StringArray availableAudioOutputs() const { return view.availableAudioOutputs(); }
    juce::String currentAudioOutput() const { return view.currentAudioOutput(); }
    juce::String selectAudioOutput(const juce::String& name) { return view.selectAudioOutput(name); }
    void setOutputMuted(bool muted) { view.setOutputMuted(muted); }
    bool setTimelineAudioFile(const juce::File& file) { return view.setTimelineAudioFile(file); }
    void previewTimelineAudio(double seconds) { view.previewTimelineAudio(seconds); }
    void stopTimelineAudio() { view.stopTimelineAudio(); }
    void setPreviewDuration(double seconds){view.setPreviewDuration(seconds);}
    void setPreparedClip(int track, int noteIndex, PreparedClip clip, double seconds) { view.setPreparedClip(track, noteIndex, std::move(clip), seconds); }
    void clearPreparedClip(int track, int noteIndex) { view.clearPreparedClip(track, noteIndex); }
    void clearPreparedClips() { view.clearPreparedClips(); }
private:
    VideoOutputView& view;
    VideoOutputHost* host=nullptr;
    std::function<void()> onClose;
};

class EffectsPanel final : public juce::Component
{
public:
    EffectsPanel(juce::Label& rn, juce::Slider& ra, juce::Slider& rs, juce::ComboBox& rstyle,
                 MidiLearnButton& rl, juce::Label& sn, juce::Slider& sa,
                 MidiLearnButton& sl, juce::ComboBox& bpmBox, juce::ComboBox& divBox,
                 juce::ToggleButton& reverbOn, juce::ToggleButton& delayOn, juce::Slider& delayLevel,
                 juce::ToggleButton& chorusOn, juce::Slider& chorusLevel,
                 juce::ToggleButton& flangerOn, juce::Slider& flangerLevel)
        : reverbName(rn), reverbAmount(ra), reverbSize(rs), reverbStyle(rstyle), reverbLearn(rl),
          stutterName(sn), stutterAmount(sa), stutterLearn(sl), bpm(bpmBox), division(divBox),
          reverbEnabled(reverbOn), delayEnabled(delayOn), delayAmount(delayLevel),
          chorusEnabled(chorusOn), chorusAmount(chorusLevel), flangerEnabled(flangerOn), flangerAmount(flangerLevel)
    {
        for (auto* c : std::array<juce::Component*, 17>{&rn,&ra,&rs,&rstyle,&rl,&sn,&sa,&sl,&bpmBox,&divBox,
             &reverbOn,&delayOn,&delayLevel,&chorusOn,&chorusLevel,&flangerOn,&flangerLevel})
            addAndMakeVisible(c);
    }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(ReadableLookAndFeel::background());
        g.setColour(ReadableLookAndFeel::neon().withAlpha(0.65f));
        g.drawFittedText("EFFETS AUDIO", 18, 12, getWidth()-36, 28, juce::Justification::centredLeft, 1);
        g.setColour(ReadableLookAndFeel::white().withAlpha(0.55f));
        g.drawFittedText(juce::String::fromUTF8(u8"Chaque effet peut \u00eatre activ\u00e9 et dos\u00e9 ind\u00e9pendamment."), 18, 42,
                         getWidth()-36, 22, juce::Justification::centredLeft, 1);
    }
    void resized() override
    {
        auto area=getLocalBounds().reduced(18); area.removeFromTop(76);
        auto colWidth=(area.getWidth()-24)/2;
        auto left=area.removeFromLeft(colWidth);
        auto right=area;
        reverbName.setBounds(left.removeFromTop(24));
        reverbEnabled.setBounds(left.removeFromTop(28));
        reverbAmount.setBounds(left.removeFromTop(32));
        reverbSize.setBounds(left.removeFromTop(32));
        reverbStyle.setBounds(left.removeFromTop(30));
        reverbLearn.setBounds(left.removeFromTop(28));
        stutterName.setBounds(right.removeFromTop(24));
        stutterAmount.setBounds(right.removeFromTop(32));
        stutterLearn.setBounds(right.removeFromTop(28));
        right.removeFromTop(8);
        auto tempo=right.removeFromTop(30);
        bpm.setBounds(tempo.removeFromLeft(tempo.getWidth()/2).reduced(2));
        division.setBounds(tempo.reduced(2));
        right.removeFromTop(10);
        delayEnabled.setBounds(right.removeFromTop(26));
        delayAmount.setBounds(right.removeFromTop(30));
        chorusEnabled.setBounds(right.removeFromTop(26));
        chorusAmount.setBounds(right.removeFromTop(30));
        flangerEnabled.setBounds(right.removeFromTop(26));
        flangerAmount.setBounds(right.removeFromTop(30));
    }
private:
    juce::Label& reverbName; juce::Slider& reverbAmount; juce::Slider& reverbSize;
    juce::ComboBox& reverbStyle; MidiLearnButton& reverbLearn;
    juce::Label& stutterName; juce::Slider& stutterAmount; MidiLearnButton& stutterLearn;
    juce::ComboBox& bpm; juce::ComboBox& division;
    juce::ToggleButton& reverbEnabled; juce::ToggleButton& delayEnabled; juce::Slider& delayAmount;
    juce::ToggleButton& chorusEnabled; juce::Slider& chorusAmount;
    juce::ToggleButton& flangerEnabled; juce::Slider& flangerAmount;
};

class EffectsWindow final : public juce::DocumentWindow
{
public:
    EffectsWindow(juce::Label& rn, juce::Slider& ra, juce::Slider& rs, juce::ComboBox& rstyle,
                  MidiLearnButton& rl, juce::Label& sn, juce::Slider& sa,
                  MidiLearnButton& sl, juce::ComboBox& bpm, juce::ComboBox& div,
                  juce::ToggleButton& reverbOn, juce::ToggleButton& delayOn, juce::Slider& delayLevel,
                  juce::ToggleButton& chorusOn, juce::Slider& chorusLevel,
                  juce::ToggleButton& flangerOn, juce::Slider& flangerLevel)
        : DocumentWindow("Effects", ReadableLookAndFeel::background(), allButtons)
    {
        setUsingNativeTitleBar(true);
        setContentOwned(new EffectsPanel(rn,ra,rs,rstyle,rl,sn,sa,sl,bpm,div,reverbOn,delayOn,delayLevel,chorusOn,chorusLevel,flangerOn,flangerLevel), true);
        setResizable(true,true);
        centreWithSize(680,440);
    }
    void closeButtonPressed() override { setVisible(false); }
};

class LooperPanel final : public juce::Component,private juce::Timer {
public:
 explicit LooperPanel(std::shared_ptr<VideoState>s):state(std::move(s)){
  for(auto*b:{&record,&play,&overdub,&stop,&undo,&clear,&tapTempo})addAndMakeVisible(*b);addAndMakeVisible(status);addAndMakeVisible(metronome);addAndMakeVisible(bars);addAndMakeVisible(tempo);
  record.setButtonText("REC");play.setButtonText("PLAY");overdub.setButtonText("OVERDUB");stop.setButtonText("STOP");undo.setButtonText("UNDO");clear.setButtonText("CLEAR");tapTempo.setButtonText("TAP TEMPO");metronome.setButtonText("Métronome");metronome.setToggleState(state->looperMetronomeEnabled.load(),juce::dontSendNotification);metronome.onClick=[this]{state->looperMetronomeEnabled.store(metronome.getToggleState());};
  for(int n:{1,2,4,8,16})bars.addItem(juce::String(n)+" mesure"+(n>1?"s":""),n);bars.setSelectedId(state->looperBars.load(),juce::dontSendNotification);bars.onChange=[this]{if(bars.getSelectedId()>0){state->looperBars.store(bars.getSelectedId());updateTarget();repaint();}};
  tapTempo.onClick=[this]{auto now=juce::Time::getMillisecondCounter();if(lastTap){int d=(int)(now-lastTap);if(d>=250&&d<=2000){tapIntervals.push_back(d);while(tapIntervals.size()>4)tapIntervals.erase(tapIntervals.begin());double sum=0;for(auto v:tapIntervals)sum+=v;int bpm=juce::jlimit(40,240,juce::roundToInt(60000.0/(sum/tapIntervals.size())));state->looperBpm.store((float)bpm);tempo.setText(juce::String(bpm)+" BPM",juce::dontSendNotification);updateTarget();}}else tapIntervals.clear();lastTap=now;};
  record.onClick=[this]{auto now=juce::Time::getMillisecondCounter();updateTarget();state->looperMidiDurationMs.store(juce::jmax(1,state->looperTargetSamples.load()*1000/44100));{const juce::ScopedLock sl(state->lock);state->looperMidiEvents.clear();state->looperMidiBackup.clear();state->looperMidiPlaybackIndex=0;}state->looperMidiStartMs.store(now);state->looperMidiLastElapsedMs.store(-1);state->looperMidiPlaying.store(false);state->looperMidiRecording.store(true);state->looperCommand.store(1);};
  play.onClick=[this]{auto now=juce::Time::getMillisecondCounter();state->looperCommand.store(2);state->looperMidiStartMs.store(now);state->looperMidiLastElapsedMs.store(-1);{const juce::ScopedLock sl(state->lock);state->looperMidiPlaybackIndex=0;std::stable_sort(state->looperMidiEvents.begin(),state->looperMidiEvents.end(),[](auto&a,auto&b){return a.timeMs<b.timeMs;});}state->looperMidiRecording.store(false);state->looperMidiPlaying.store(state->looperMidiDurationMs.load()>0);};
  overdub.onClick=[this]{auto now=juce::Time::getMillisecondCounter();if(state->looperMidiDurationMs.load()<=0)return;{const juce::ScopedLock sl(state->lock);state->looperMidiBackup=state->looperMidiEvents;}state->looperMidiStartMs.store(now);state->looperMidiRecording.store(true);state->looperCommand.store(3);};
  stop.onClick=[this]{auto now=juce::Time::getMillisecondCounter();if(state->looperMidiRecording.load())state->looperMidiDurationMs.store(juce::jmax(1,(int)(now-state->looperMidiStartMs.load())));{const juce::ScopedLock sl(state->lock);std::stable_sort(state->looperMidiEvents.begin(),state->looperMidiEvents.end(),[](auto&a,auto&b){return a.timeMs<b.timeMs;});}state->looperMidiRecording.store(false);state->looperMidiPlaying.store(false);state->looperCommand.store(4);};
  undo.onClick=[this]{state->looperCommand.store(6);{const juce::ScopedLock sl(state->lock);if(!state->looperMidiBackup.empty())state->looperMidiEvents=state->looperMidiBackup;}state->looperMidiRecording.store(false);};
  clear.onClick=[this]{state->looperCommand.store(5);state->looperMidiRecording.store(false);state->looperMidiPlaying.store(false);state->looperMidiDurationMs.store(0);state->looperTargetSamples.store(0);{const juce::ScopedLock sl(state->lock);state->looperMidiEvents.clear();state->looperMidiBackup.clear();state->looperMidiPlaybackIndex=0;}};
  tempo.setText(juce::String(juce::roundToInt(state->looperBpm.load()))+" BPM",juce::dontSendNotification);updateTarget();startTimerHz(20);
 }
 void paint(juce::Graphics&g)override{g.fillAll(ReadableLookAndFeel::background());g.setColour(ReadableLookAndFeel::neon());g.setFont(ReadableLookAndFeel::uiFont(20,juce::Font::bold));g.drawText("LIVE LOOPER | MIDI + AUDIO INTERNE",18,12,getWidth()-36,30,juce::Justification::centredLeft);g.setColour(ReadableLookAndFeel::white());g.setFont(ReadableLookAndFeel::uiFont(13));g.drawText("Audio capturé uniquement depuis la sortie interne du logiciel.",18,44,getWidth()-36,24,juce::Justification::centredLeft);int n=juce::jmax(1,state->looperBars.load());float w=(float)grid.getWidth()/n;g.setColour(juce::Colour(0xff151d15));g.fillRoundedRectangle(grid.toFloat(),5);for(int bar=0;bar<n;++bar){int x=grid.getX()+juce::roundToInt(bar*w);g.setColour(juce::Colour(0xff263326));g.fillRect(x+1,grid.getY()+1,juce::jmax(1,juce::roundToInt(w)-2),grid.getHeight()-2);g.setColour(ReadableLookAndFeel::neon());g.drawVerticalLine(x,(float)grid.getY(),(float)grid.getBottom());g.setColour(ReadableLookAndFeel::white());g.setFont(ReadableLookAndFeel::uiFont(12,juce::Font::bold));g.drawText("MESURE "+juce::String(bar+1),x+5,grid.getY()+4,juce::jmax(30,juce::roundToInt(w)-10),18,juce::Justification::centredLeft);for(int beat=1;beat<4;++beat){int bx=x+juce::roundToInt(w*beat/4.0f);g.setColour(juce::Colour(0xff465046));g.drawVerticalLine(bx,(float)grid.getY()+25,(float)grid.getBottom()-2);}}if(state->looperMidiRecording.load()||state->looperMode.load()==1||state->looperMode.load()==3){g.setColour(juce::Colour(0xffff3030));g.fillEllipse(getWidth()-42,14,12,12);g.setColour(juce::Colours::white);g.setFont(ReadableLookAndFeel::uiFont(12,juce::Font::bold));g.drawText("REC",getWidth()-26,10,40,20,juce::Justification::centredLeft);}}
 void resized()override{auto a=getLocalBounds().reduced(18);a.removeFromTop(78);auto r=a.removeFromTop(42);record.setBounds(r.removeFromLeft(72));r.removeFromLeft(6);play.setBounds(r.removeFromLeft(72));r.removeFromLeft(6);overdub.setBounds(r.removeFromLeft(104));r.removeFromLeft(6);stop.setBounds(r.removeFromLeft(72));r.removeFromLeft(6);undo.setBounds(r.removeFromLeft(72));r.removeFromLeft(6);clear.setBounds(r.removeFromLeft(72));a.removeFromTop(12);auto row=a.removeFromTop(34);metronome.setBounds(row.removeFromLeft(125));row.removeFromLeft(12);tapTempo.setBounds(row.removeFromLeft(110));row.removeFromLeft(8);tempo.setBounds(row.removeFromLeft(75));row.removeFromLeft(12);bars.setBounds(row.removeFromLeft(145));a.removeFromTop(12);grid=a.removeFromTop(92);a.removeFromTop(8);status.setBounds(a.removeFromTop(28));}
private:
 void updateTarget(){int n=juce::jlimit(1,16,bars.getSelectedId()>0?bars.getSelectedId():state->looperBars.load());int bpm=juce::jlimit(40,240,juce::roundToInt(state->looperBpm.load()));state->looperTargetSamples.store(juce::roundToInt(44100.0*60.0/bpm*4.0*n));}
 void timerCallback()override{int m=state->looperMode.load();if(state->looperMidiRecording.load()&&m!=1&&m!=3)state->looperMidiRecording.store(false);int d=state->looperMidiDurationMs.load();juce::String t=m==1?"Enregistrement audio":m==2?"Lecture audio":m==3?"Overdub audio":"Arrêt";if(d>0)t+=" | MIDI : "+juce::String(d/1000.0,2)+" s";t+=" | "+(state->looperMidiRecording.load()?juce::String("REC MIDI"):state->looperMidiPlaying.load()?juce::String("PLAY MIDI"):juce::String("MIDI STOP"));if(state->looperMetronomeEnabled.load())t+=" | MÉTRONOME ON";status.setText(t,juce::dontSendNotification);undo.setEnabled(state->looperUndoAvailable.load());repaint();}
 std::shared_ptr<VideoState>state;juce::TextButton record,play,overdub,stop,undo,clear,tapTempo;juce::ToggleButton metronome;juce::ComboBox bars;juce::Label status,tempo;juce::Rectangle<int>grid;juce::uint32 lastTap=0;std::vector<int>tapIntervals;
};
class LooperWindow final:public juce::DocumentWindow{public:explicit LooperWindow(std::shared_ptr<VideoState>s):DocumentWindow("Looper live",ReadableLookAndFeel::background(),allButtons){setUsingNativeTitleBar(true);setContentOwned(new LooperPanel(std::move(s)),true);setResizable(true,true);centreWithSize(900,370);}void closeButtonPressed()override{setVisible(false);}};
class MidiZonePanel final : public juce::Component, private juce::Timer {
public:
 MidiZonePanel(std::shared_ptr<VideoState> s,juce::PropertiesFile& p,std::function<void()> changed):state(std::move(s)),settings(p),onChanged(std::move(changed)){
  const char* names[]={"Rouge","Bleu","Vert","Orange","Violet","Turquoise","Rose","Jaune citron"};
  addAndMakeVisible(resetButton);resetButton.setButtonText(juce::String::fromUTF8(u8"Tout réinitialiser"));resetButton.onClick=[this]{state->learnVideoZoneEdge.store(-1);state->videoZonesEnabled.store(false);for(int i=0;i<4;++i){state->videoZoneStart[(size_t)i].store(24+i*24);state->videoZoneEnd[(size_t)i].store(47+i*24);settings.setValue("videoZoneStart"+juce::String(i+1),24+i*24);settings.setValue("videoZoneEnd"+juce::String(i+1),47+i*24);}settings.setValue("videoZonesEnabled",false);settings.saveIfNeeded();if(onChanged)onChanged();repaint();};
  for(int i=0;i<4;++i){auto n=(size_t)i;addAndMakeVisible(trackLabels[n]);addAndMakeVisible(startLabels[n]);addAndMakeVisible(endLabels[n]);addAndMakeVisible(startButtons[n]);addAndMakeVisible(endButtons[n]);addAndMakeVisible(colours[n]);trackLabels[n].setText("VIDEO "+juce::String(i+1),juce::dontSendNotification);startButtons[n].setButtonText("Apprendre debut");endButtons[n].setButtonText("Apprendre fin");startButtons[n].onClick=[this,i]{state->learnVideoZoneEdge.store(i*2);};endButtons[n].onClick=[this,i]{state->learnVideoZoneEdge.store(i*2+1);};for(int c=0;c<8;++c)colours[n].addItem(juce::String::fromUTF8(names[c]),c+1);colours[n].setSelectedId(state->videoZoneColour[n].load()+1,juce::dontSendNotification);colours[n].onChange=[this,i]{int v=colours[(size_t)i].getSelectedId()-1;state->videoZoneColour[(size_t)i].store(v);settings.setValue("videoZoneColour"+juce::String(i+1),v);settings.saveIfNeeded();refreshPalette();if(onChanged)onChanged();};}startTimerHz(10);refreshPalette();}
 void paint(juce::Graphics& g)override{g.fillAll(ReadableLookAndFeel::background());g.setColour(ReadableLookAndFeel::neon());g.setFont(ReadableLookAndFeel::uiFont(20,juce::Font::bold));g.drawText(juce::String::fromUTF8(u8"ZONES MIDI DU CLAVIER"),18,12,getWidth()-36,30,juce::Justification::centredLeft);g.setColour(ReadableLookAndFeel::white());g.setFont(ReadableLookAndFeel::uiFont(13));g.drawText(juce::String::fromUTF8(u8"Clique sur Apprendre puis joue une touche pour définir chaque limite."),18,44,getWidth()-36,24,juce::Justification::centredLeft);}
 void resized()override{auto a=getLocalBounds().reduced(18);a.removeFromTop(78);resetButton.setBounds(a.removeFromTop(34).removeFromLeft(190));a.removeFromTop(8);for(int i=0;i<4;++i){auto r=a.removeFromTop(48);trackLabels[(size_t)i].setBounds(r.removeFromLeft(92));startLabels[(size_t)i].setBounds(r.removeFromLeft(105));r.removeFromLeft(5);startButtons[(size_t)i].setBounds(r.removeFromLeft(125));r.removeFromLeft(8);endLabels[(size_t)i].setBounds(r.removeFromLeft(105));r.removeFromLeft(5);endButtons[(size_t)i].setBounds(r.removeFromLeft(125));r.removeFromLeft(8);colours[(size_t)i].setBounds(r.removeFromLeft(140));a.removeFromTop(8);}}
private:
 void refreshPalette(){for(int i=0;i<4;++i){auto c=videoZoneColour(state->videoZoneColour[(size_t)i].load());trackLabels[(size_t)i].setColour(juce::Label::textColourId,c);for(auto* b:{&startButtons[(size_t)i],&endButtons[(size_t)i]}){b->setColour(juce::TextButton::buttonColourId,c.withAlpha(.16f));b->setColour(juce::TextButton::textColourOffId,c.brighter(.3f));}}}
 void timerCallback()override{for(int i=0;i<4;++i){int a=state->videoZoneStart[(size_t)i].load(),b=state->videoZoneEnd[(size_t)i].load(),learn=state->learnVideoZoneEdge.load();startLabels[(size_t)i].setText(midiKeyName(a),juce::dontSendNotification);endLabels[(size_t)i].setText(midiKeyName(b),juce::dontSendNotification);startButtons[(size_t)i].setButtonText(learn==i*2?juce::String::fromUTF8(u8"Joue une touche..."):juce::String::fromUTF8("Apprendre debut"));endButtons[(size_t)i].setButtonText(learn==i*2+1?juce::String::fromUTF8(u8"Joue une touche..."):juce::String::fromUTF8("Apprendre fin"));if(learn<0){settings.setValue("videoZoneStart"+juce::String(i+1),a);settings.setValue("videoZoneEnd"+juce::String(i+1),b);}}settings.setValue("videoZonesEnabled",state->videoZonesEnabled.load());settings.saveIfNeeded();}
 std::shared_ptr<VideoState> state;juce::PropertiesFile& settings;std::function<void()> onChanged;juce::TextButton resetButton;std::array<juce::Label,4> trackLabels,startLabels,endLabels;std::array<juce::TextButton,4> startButtons,endButtons;std::array<juce::ComboBox,4> colours;
};
class MidiZoneWindow final:public juce::DocumentWindow{public:MidiZoneWindow(std::shared_ptr<VideoState>s,juce::PropertiesFile&p,std::function<void()> changed):DocumentWindow("Zones MIDI",ReadableLookAndFeel::background(),allButtons){setUsingNativeTitleBar(true);setContentOwned(new MidiZonePanel(std::move(s),p,std::move(changed)),true);setResizable(true,true);centreWithSize(850,330);}void closeButtonPressed()override{setVisible(false);}};

class EncodingDiagnosticComponent final : public juce::Component {
public:
    EncodingDiagnosticComponent() {
        setSize(620, 310);
        const auto accent = juce::String::charToString((juce::juce_wchar)0x00e9);
        const juce::String byCodePoint = juce::String("D") + accent + "part - R" + accent + "verb" + accent + "ration";
        const char utf8Bytes[] = { 'D', (char)0xc3, (char)0xa9, 'p', 'a', 'r', 't', 0 };
        const auto byUtf8 = juce::String::fromUTF8(utf8Bytes);
        const auto byLiteral = juce::String::fromUTF8(u8"D\u00e9part - R\u00e9verb\u00e9ration");
        addAndMakeVisible(utf8Label); addAndMakeVisible(codePointLabel); addAndMakeVisible(literalLabel);
        utf8Label.setText(byUtf8, juce::dontSendNotification);
        codePointLabel.setText(byCodePoint, juce::dontSendNotification);
        literalLabel.setText(byLiteral, juce::dontSendNotification);
        for (auto* label : { &utf8Label, &codePointLabel, &literalLabel }) {
            label->setFont(juce::Font(juce::FontOptions("Tahoma", 19.0f, juce::Font::plain)));
            label->setColour(juce::Label::textColourId, juce::Colours::white);
            label->setJustificationType(juce::Justification::centredLeft);
        }
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xff202020)); g.setColour(juce::Colours::white);
        g.setFont(juce::Font(juce::FontOptions("Tahoma", 15.0f, juce::Font::bold)));
        g.drawText("TEST D'ENCODAGE WINDOWS / JUCE", 18, 12, getWidth()-36, 28, juce::Justification::centredLeft);
        g.setFont(juce::Font(juce::FontOptions("Tahoma", 13.0f, juce::Font::plain)));
        g.drawText("A. Decode depuis des octets UTF-8 explicites", 18, 52, getWidth()-36, 22, juce::Justification::centredLeft);
        g.drawText("B. Construction directe avec le code Unicode U+00E9", 18, 116, getWidth()-36, 22, juce::Justification::centredLeft);
        g.drawText("C. Litteral C++ UTF-8", 18, 180, getWidth()-36, 22, juce::Justification::centredLeft);
        g.drawText("Les trois lignes doivent afficher : Depart - Reverberation (avec accents)", 18, 250, getWidth()-36, 30, juce::Justification::centredLeft);
    }
    void resized() override {
        utf8Label.setBounds(24, 76, getWidth()-48, 30);
        codePointLabel.setBounds(24, 140, getWidth()-48, 30);
        literalLabel.setBounds(24, 204, getWidth()-48, 30);
    }
private:
    juce::Label utf8Label, codePointLabel, literalLabel;
};


class ArrangementTimeline final : public juce::Component, private juce::Timer
{
public:
    std::function<void(int)> onOpenRiff;
    std::function<void()> onTransportPlay, onTransportPause, onTransportStop, onPanic, onChanged;
    explicit ArrangementTimeline(std::shared_ptr<VideoState> s) : state(std::move(s))
    {
        addAndMakeVisible(playButton); addAndMakeVisible(pauseButton);
        addAndMakeVisible(stopButton); addAndMakeVisible(panicButton);
        addAndMakeVisible(loopButton);
        playButton.setButtonText("Lire"); pauseButton.setButtonText("Pause");
        stopButton.setButtonText("Stop"); panicButton.setButtonText("PANIC");
        loopButton.setButtonText("Boucle");
        playButton.onClick=[this]{playing=true;paused=false;if(onTransportPlay)onTransportPlay();repaint();};
        pauseButton.onClick=[this]{paused=true;playing=false;if(onTransportPause)onTransportPause();repaint();};
        stopButton.onClick=[this]{playing=false;paused=false;if(onTransportStop)onTransportStop();repaint();};
        panicButton.onClick=[this]{playing=false;paused=false;if(onPanic)onPanic();repaint();};
        loopButton.setClickingTogglesState(true);
        loopButton.onClick=[this]{loopEnabled=loopButton.getToggleState();state->arrangementLoopEnabled.store(loopEnabled);if(onChanged)onChanged();repaint();};
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        startTimerHz(30);
    }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xff080b08));
        auto r=getLocalBounds().toFloat();
        g.setColour(juce::Colour(0xff192219));g.fillRoundedRectangle(r,6.0f);
        g.setColour(ReadableLookAndFeel::white());g.setFont(ReadableLookAndFeel::uiFont(15.0f,juce::Font::bold));
        g.drawText("ARRANGEMENT | 4 PISTES | 1 BLOC = 1 MESURE",12,4,getWidth()-24,24,juce::Justification::centredLeft);
        const int header=92, top=38, rowH=42, gridX=header+8, usable=juce::jmax(1,getWidth()-gridX-12);
        const float barW=(float)usable/16.0f;
        for(int bar=0;bar<16;++bar){
            const int x=gridX+juce::roundToInt(bar*barW);
            g.setColour(juce::Colour(0xff263326));g.drawVerticalLine(x,(float)top,(float)(top+4*rowH));
            g.setColour(ReadableLookAndFeel::white().withAlpha(0.55f));g.setFont(ReadableLookAndFeel::uiFont(10.0f));
            g.drawText(juce::String(bar+1),x+2,top-12,30,12,juce::Justification::centredLeft);
        }
        for(int track=0;track<4;++track){
            const int y=top+track*rowH;
            const bool muted=state->trackMuted[(size_t)track].load();
            const int muteCC=state->trackMuteCC[(size_t)track].load();
            g.setColour(muted?juce::Colour(0xff343b34):juce::Colour(0xff202a20));
            g.fillRoundedRectangle(4.0f,(float)y+2.0f,(float)header-4.0f,(float)rowH-4.0f,4.0f);
            g.setColour(ReadableLookAndFeel::white());g.setFont(ReadableLookAndFeel::uiFont(12.0f,juce::Font::bold));
            g.drawText("PISTE "+juce::String(track+1),10,y+3,72,17,juce::Justification::centredLeft);
            g.setFont(ReadableLookAndFeel::uiFont(10.0f));g.setColour(muted?juce::Colours::orange:ReadableLookAndFeel::neon());
            g.drawText((muted?"MUTE":"ON")+juce::String("  CC ")+(muteCC<0?juce::String("--"):juce::String(muteCC)),10,y+20,78,13,juce::Justification::centredLeft);
            for(int bar=0;bar<16;++bar){
                const int x=gridX+juce::roundToInt(bar*barW), right=gridX+juce::roundToInt((bar+1)*barW);
                g.setColour(juce::Colour(0xff111811));g.fillRect(x+1,y+3,right-x-2,rowH-6);
                if(state->arrangementBlocks[(size_t)track][(size_t)bar].load()){
                    g.setColour(muted?juce::Colour(0xff596459):juce::Colour(0xff247b36));
                    g.fillRoundedRectangle((float)x+2,(float)y+5,(float)(right-x-4),(float)rowH-10,4.0f);
                    g.setColour(juce::Colours::white);g.setFont(ReadableLookAndFeel::uiFont(10.0f));
                    g.drawText("RIFF "+juce::String(track+1),(float)x+4,(float)y+7,(float)(right-x-8),(float)rowH-14,juce::Justification::centred);
                }
            }
        }
        const bool showLoop=loopSelecting || state->arrangementLoopEnabled.load();
        const int shownLoopStart=loopSelecting?loopStart:juce::jlimit(0,15,state->arrangementLoopStart.load());
        const int shownLoopEnd=loopSelecting?loopEnd:juce::jlimit(shownLoopStart+1,16,state->arrangementLoopEnd.load());
        if(showLoop && shownLoopEnd>shownLoopStart){
            const float x1=(float)gridX+shownLoopStart*barW,x2=(float)gridX+shownLoopEnd*barW;
            g.setColour(ReadableLookAndFeel::neon().withAlpha(0.13f));g.fillRect(x1,(float)top,x2-x1,(float)(4*rowH));
            g.setColour(ReadableLookAndFeel::neon());g.drawRect(x1,(float)top,x2-x1,(float)(4*rowH),1.5f);
        }
        const int position=juce::jlimit(0,255,state->arrangementPositionStep.load());
        const float playX=(float)gridX+((float)position/16.0f)*barW;
        if(state->riffPlaying.load()){
            g.setColour(ReadableLookAndFeel::neon());
            g.drawLine(playX,(float)top,playX,(float)(top+4*rowH),2.0f);
            g.fillEllipse((float)getWidth()-18,8,8,8);
        }
    }
    void timerCallback() override {
        playing=state->riffPlaying.load() && !state->riffPaused.load();
        paused=state->riffPaused.load();
        loopEnabled=state->arrangementLoopEnabled.load();
        loopButton.setToggleState(loopEnabled,juce::dontSendNotification);
        if(!loopSelecting) {
            loopStart=state->arrangementLoopStart.load();
            loopEnd=state->arrangementLoopEnd.load();
        }
        repaint();
    }
    void resized() override
    {
        auto area=getLocalBounds().reduced(8);auto bar=area.removeFromTop(28);bar.removeFromLeft(250);
        playButton.setBounds(bar.removeFromLeft(62));bar.removeFromLeft(4);
        pauseButton.setBounds(bar.removeFromLeft(66));bar.removeFromLeft(4);
        stopButton.setBounds(bar.removeFromLeft(58));bar.removeFromLeft(4);
        panicButton.setBounds(bar.removeFromLeft(72));bar.removeFromLeft(4);
        loopButton.setBounds(bar.removeFromLeft(72));
    }
    void mouseDown(const juce::MouseEvent& e) override
    {
        const int header=92,top=38,rowH=42,gridX=header+8,usable=juce::jmax(1,getWidth()-gridX-12);
        if(e.position.x<header && e.position.y>=top){
            const int track=juce::jlimit(0,3,(int)((e.position.y-top)/rowH));
            if(e.mods.isRightButtonDown()){
                state->learnTrackMute.store(track);repaint();return;
            }
            state->trackMuted[(size_t)track].store(!state->trackMuted[(size_t)track].load());repaint();if(onChanged)onChanged();return;
        }
        if(e.position.x<gridX||e.position.y<top)return;
        const int bar=juce::jlimit(0,15,(int)((e.position.x-gridX)/(float)usable*16.0f));
        const int track=juce::jlimit(0,3,(int)((e.position.y-top)/rowH));
        if(e.mods.isRightButtonDown()){
            state->arrangementBlocks[(size_t)track][(size_t)bar].store(false);
            repaint();if(onChanged)onChanged();return;
        }
        if(e.mods.isShiftDown()){loopSelecting=true;loopStart=bar;loopEnd=bar+1;repaint();return;}
        if(state->arrangementBlocks[(size_t)track][(size_t)bar].load()){
            if(onOpenRiff)onOpenRiff(track);
        }else{
            state->arrangementBlocks[(size_t)track][(size_t)bar].store(true);
            if(onChanged)onChanged();repaint();
            if(onOpenRiff)onOpenRiff(track);
        }
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if(!loopSelecting)return;
        const int gridX=100,usable=juce::jmax(1,getWidth()-gridX-12);
        const int bar=juce::jlimit(0,16,(int)((e.position.x-gridX)/(float)usable*16.0f));
        loopEnd=juce::jmax(loopStart+1,bar);repaint();
    }
    void mouseUp(const juce::MouseEvent&) override {if(loopSelecting){
        loopSelecting=false;loopEnabled=true;state->arrangementLoopStart.store(loopStart);state->arrangementLoopEnd.store(loopEnd);
        state->arrangementLoopEnabled.store(true);loopButton.setToggleState(true,juce::dontSendNotification);
        if(onChanged)onChanged();repaint();
    }}
    bool isTrackMuted(int track)const{return track>=0&&track<4?state->trackMuted[(size_t)track].load():false;}
private:
    juce::TextButton playButton,pauseButton,stopButton,panicButton,loopButton;
    std::shared_ptr<VideoState> state;
    bool playing=false,paused=false,loopEnabled=false,loopSelecting=false;
    int loopStart=0,loopEnd=0;
};

class MarkerEditorContent final : public juce::Component, private juce::Timer {
public:
    ~MarkerEditorContent() override { setLookAndFeel(nullptr); }
    MarkerEditorContent(std::shared_ptr<VideoState> s, juce::LookAndFeel& laf, std::array<juce::TextButton,4>& videoButtons,
        juce::Component& preview, juce::Component& previewPlay, juce::Component& previewPause,
        juce::Component& previewStop, juce::Viewport& viewport, juce::Component& waveform,
        juce::Component& add, juce::Component& erase, juce::Component& detect,
        juce::Component& mode, juce::Component& sensitivity, juce::Component& note,
        juce::Component& octave, juce::Component& duration, juce::Component& preload,
        juce::Component& preloadAll, juce::Component& unload, juce::Component& clear,
        juce::Component& undo, juce::Component& redo, juce::Component& compact,
        juce::Component& progress, juce::Component& status)
        : state(std::move(s)), videoButtons(videoButtons), videoPreview(preview), playPreview(previewPlay),
          pausePreview(previewPause), stopPreview(previewStop), timelineViewport(viewport), pinnedWaveform(waveform),
          addMarker(add), eraseMarker(erase), autoMarker(detect), detectionMode(mode),
          detectionSensitivity(sensitivity), noteChoice(note), octaveChoice(octave),
          clipDurationChoice(duration), preloadClip(preload), preloadAll(preloadAll),
          unloadAll(unload), clearAll(clear), undoMarkers(undo), redoMarkers(redo),
          compactMarkers(compact), preloadProgress(progress), videoStatus(status) {
        setLookAndFeel(&laf);
        for(auto& button:videoButtons)addAndMakeVisible(button);
        for(auto* component:std::array<juce::Component*,22>{{
            &videoPreview,&playPreview,&pausePreview,&stopPreview,&timelineViewport,&pinnedWaveform,
            &addMarker,&eraseMarker,&autoMarker,&detectionMode,&detectionSensitivity,&noteChoice,
            &octaveChoice,&clipDurationChoice,&preloadClip,&preloadAll,&unloadAll,&clearAll,
            &undoMarkers,&redoMarkers,&compactMarkers,&videoStatus
        }}) addAndMakeVisible(*component);
        addAndMakeVisible(preloadProgress);
        addAndMakeVisible(detectedNoteLabel);detectedNoteLabel.setJustificationType(juce::Justification::centredLeft);detectedNoteLabel.setColour(juce::Label::backgroundColourId,juce::Colour(0xff172317));detectedNoteLabel.setColour(juce::Label::textColourId,juce::Colours::white);detectedNoteLabel.setText("MIDI : en attente d'une note",juce::dontSendNotification);startTimerHz(15);
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(ReadableLookAndFeel::background());
        g.setColour(ReadableLookAndFeel::neon());
        g.setFont(ReadableLookAndFeel::uiFont(19.0f,juce::Font::bold));
        g.drawText("EDITEUR DE MARQUEURS VIDEO",18,10,getWidth()-36,28,juce::Justification::centredLeft);
        g.setColour(ReadableLookAndFeel::white());
        g.setFont(ReadableLookAndFeel::uiFont(12.0f));
        g.drawText("Choisis une vidéo, puis place et ajuste ses repères sur la timeline.",18,39,getWidth()-36,20,juce::Justification::centredLeft);
    }
    void resized() override {
        auto area=getLocalBounds().reduced(16);
        area.removeFromTop(64);
        auto selector=area.removeFromTop(34);
        const int buttonWidth=juce::jmax(120,(selector.getWidth()-18)/4);
        for(int i=0;i<4;++i){auto b=selector.removeFromLeft(buttonWidth);videoButtons[(size_t)i].setBounds(b);if(i<3)selector.removeFromLeft(6);}
        area.removeFromTop(7);
        detectedNoteLabel.setBounds(area.removeFromTop(28));area.removeFromTop(5);
        auto previewRow=area.removeFromTop(250);
        videoPreview.setBounds(previewRow.removeFromLeft(previewRow.getWidth()-250));
        previewRow.removeFromLeft(8);
        auto transport=previewRow;
        playPreview.setBounds(transport.removeFromTop(34));transport.removeFromTop(6);
        pausePreview.setBounds(transport.removeFromTop(34));transport.removeFromTop(6);
        stopPreview.setBounds(transport.removeFromTop(34));
        area.removeFromTop(8);
        pinnedWaveform.setBounds(area.removeFromTop(74));
        area.removeFromTop(5);
        timelineViewport.setBounds(area.removeFromTop(juce::jmax(220,area.getHeight()-205)));
        if(auto* viewed=timelineViewport.getViewedComponent()) viewed->setSize(timelineViewport.getWidth(),viewed->getHeight());
        area.removeFromTop(8);
        auto row1=area.removeFromTop(32);
        addMarker.setBounds(row1.removeFromLeft(205)); row1.removeFromLeft(6);
        eraseMarker.setBounds(row1.removeFromLeft(155)); row1.removeFromLeft(6);
        autoMarker.setBounds(row1.removeFromLeft(170)); row1.removeFromLeft(6);
        detectionMode.setBounds(row1.removeFromLeft(155)); row1.removeFromLeft(6);
        detectionSensitivity.setBounds(row1.removeFromLeft(100));
        area.removeFromTop(5);
        auto row2=area.removeFromTop(32);
        noteChoice.setBounds(row2.removeFromLeft(140)); row2.removeFromLeft(8);
        octaveChoice.setBounds(row2.removeFromLeft(140)); row2.removeFromLeft(8);
        clipDurationChoice.setBounds(row2.removeFromLeft(140)); row2.removeFromLeft(8);
        preloadClip.setBounds(row2.removeFromLeft(205)); row2.removeFromLeft(6);
        preloadAll.setBounds(row2.removeFromLeft(180)); row2.removeFromLeft(6);
        unloadAll.setBounds(row2.removeFromLeft(180));
        area.removeFromTop(5);
        auto row3=area.removeFromTop(30);
        clearAll.setBounds(row3.removeFromLeft(170)); row3.removeFromLeft(6);
        undoMarkers.setBounds(row3.removeFromLeft(90)); row3.removeFromLeft(5);
        redoMarkers.setBounds(row3.removeFromLeft(90)); row3.removeFromLeft(5);
        compactMarkers.setBounds(row3.removeFromLeft(190)); row3.removeFromLeft(8);
        preloadProgress.setBounds(row3.removeFromLeft(170)); row3.removeFromLeft(8);
        videoStatus.setBounds(row3);
    }
private:
    void timerCallback() override {const int note=state->lastDetectedMidiNote.load(),track=state->lastDetectedMidiTrack.load();const auto age=juce::Time::getMillisecondCounter()-state->lastDetectedMidiMs.load();if(note>=0&&track>=0&&age<1800){static const juce::Colour colours[]={juce::Colour(0xffff5555),juce::Colour(0xff5599ff),juce::Colour(0xff55dd77),juce::Colour(0xffffaa44)};detectedNoteLabel.setText("NOTE DÉTECTÉE : "+midiKeyName(note)+"   |   VIDÉO "+juce::String(track+1),juce::dontSendNotification);detectedNoteLabel.setColour(juce::Label::textColourId,colours[juce::jlimit(0,3,track)].brighter(.35f));}else detectedNoteLabel.setText("MIDI : en attente d'une note",juce::dontSendNotification);}
    std::shared_ptr<VideoState> state;juce::Label detectedNoteLabel;
    std::array<juce::TextButton,4>& videoButtons;
    juce::Component& videoPreview; juce::Component& playPreview; juce::Component& pausePreview; juce::Component& stopPreview;
    juce::Viewport& timelineViewport;
    juce::Component& pinnedWaveform;
    juce::Component& addMarker; juce::Component& eraseMarker; juce::Component& autoMarker;
    juce::Component& detectionMode; juce::Component& detectionSensitivity;
    juce::Component& noteChoice; juce::Component& octaveChoice; juce::Component& clipDurationChoice;
    juce::Component& preloadClip; juce::Component& preloadAll; juce::Component& unloadAll;
    juce::Component& clearAll; juce::Component& undoMarkers; juce::Component& redoMarkers; juce::Component& compactMarkers;
    juce::Component& preloadProgress; juce::Component& videoStatus;
};

class MarkerEditorWindow final : public juce::DocumentWindow {
public:
    MarkerEditorWindow(juce::Colour background,std::function<void()> callback)
        : juce::DocumentWindow("Éditeur de marqueurs",background,juce::DocumentWindow::allButtons),onClose(std::move(callback)) {}
    void closeButtonPressed() override {setVisible(false);if(onClose)onClose();}
private:
    std::function<void()> onClose;
};

class MainView final : public juce::Component, private juce::Timer, private juce::KeyListener {
public:
    MainView():state(std::make_shared<VideoState>()),router(state),timeline(state),pinnedWaveform(timeline),videoView(std::make_unique<VideoOutputView>(state)){
        juce::PropertiesFile::Options o;o.applicationName="MIDI Video Player";o.filenameSuffix="settings";o.folderName="MIDI Video Player";
        settings=std::make_unique<juce::PropertiesFile>(o);
        auto path=settings->getValue("video");
        clipDuration = juce::jlimit(0.2, 8.0, settings->getDoubleValue("clipDuration", 2.0));
        for(int i=0;i<MaxNotes;++i){auto key="markers"+juce::String(i);state->markers[(size_t)i]=parseMarkers(settings->getValue(key));state->videoMarkers[0][(size_t)i]=state->markers[(size_t)i];}
        for(int track=0;track<4;++track){state->videoZoneStart[(size_t)track].store(settings->getIntValue("videoZoneStart"+juce::String(track+1),24+track*24));state->videoZoneEnd[(size_t)track].store(settings->getIntValue("videoZoneEnd"+juce::String(track+1),47+track*24));state->videoZoneColour[(size_t)track].store(settings->getIntValue("videoZoneColour"+juce::String(track+1),track));}
        state->octaveCount=juce::jlimit(1,MaxOctaves,settings->getIntValue("octaveCount",1));
        timelineViewport.setViewedComponent(&timeline,false); timeline.refreshHeight(); addAndMakeVisible(pinnedWaveform); addAndMakeVisible(timelineViewport); addAndMakeVisible(arrangementTimeline); addAndMakeVisible(*videoView); videoStatus.setColour(juce::Label::textColourId,juce::Colour(0xff39ff14));videoStatus.setText(juce::String::fromUTF8(u8"Aucune vid\u00e9o charg\u00e9e"),juce::dontSendNotification);
        ReadableLookAndFeel::selectedFontName()=settings->getValue("uiFont","Tahoma");
        setLookAndFeel(&readableLookAndFeel);
        addKeyListener(this);
        setWantsKeyboardFocus(true);
        addAndMakeVisible(fileMenuButton);addAndMakeVisible(effectsMenuButton);addAndMakeVisible(settingsMenuButton);addAndMakeVisible(volumeLabel);addAndMakeVisible(volumeSlider);
         addAndMakeVisible(newProject);addAndMakeVisible(openProject);addAndMakeVisible(saveProject);addAndMakeVisible(saveAsProject);addAndMakeVisible(riffButton);addAndMakeVisible(effectsButton);addAndMakeVisible(appearanceBackground);addAndMakeVisible(appearanceAccent);addAndMakeVisible(pcKeyboardButton);addAndMakeVisible(pcOctaveChoice);
         newProject.setVisible(false);openProject.setVisible(false);saveProject.setVisible(false);saveAsProject.setVisible(false);riffButton.setVisible(false);effectsButton.setVisible(false);appearanceBackground.setVisible(false);appearanceAccent.setVisible(false);pcKeyboardButton.setVisible(false);pcOctaveChoice.setVisible(false);
        addAndMakeVisible(markerEditorButton);markerEditorButton.setButtonText(juce::String::fromUTF8(u8"Éditeur de marqueurs"));markerEditorButton.onClick=[this]{openMarkerEditor();};addAndMakeVisible(midiVideoChoice);for(int i=1;i<=4;++i)midiVideoChoice.addItem("Vidéo "+juce::String(i),i);midiVideoChoice.setSelectedId(settings->getIntValue("midiVideoTrack",1),juce::dontSendNotification);state->selectedMidiVideoTrack.store(juce::jlimit(0,3,midiVideoChoice.getSelectedId()-1));midiVideoChoice.onChange=[this]{selectMarkerVideo(midiVideoChoice.getSelectedId()-1);};addAndMakeVisible(videoModeButton);videoModeButton.setButtonText(juce::String::fromUTF8(u8"D\u00e9tacher la vid\u00e9o"));videoModeButton.onClick=[this]{toggleVideoMode();};addAndMakeVisible(openVideo);addAndMakeVisible(addVideoTrackButton);addAndMakeVisible(play);addAndMakeVisible(pause);addAndMakeVisible(stop);addAndMakeVisible(panicButton);addAndMakeVisible(addMarker);addAndMakeVisible(eraseMarker);addAndMakeVisible(autoMarkerButton);addAndMakeVisible(clearAllMarkersButton);addAndMakeVisible(undoMarkersButton);addAndMakeVisible(redoMarkersButton);addAndMakeVisible(detectionSensitivity);addAndMakeVisible(noteChoice);addAndMakeVisible(octaveChoice);addAndMakeVisible(clipDurationChoice);addAndMakeVisible(preloadClipButton);addAndMakeVisible(preloadAllButton);addAndMakeVisible(unloadAllButton);addAndMakeVisible(preloadProgressBar);addAndMakeVisible(preloadStatusLabel);addAndMakeVisible(videoStatus);
        fileMenuButton.setButtonText("Fichier");effectsMenuButton.setButtonText("Effets");settingsMenuButton.setButtonText(juce::String::fromUTF8(u8"Param\u00e8tres"));
         auto showPopup=[this](juce::TextButton& anchor,juce::PopupMenu menu,std::function<void(int)> callback){menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&anchor),[callback](int result){if(callback)callback(result);});};
         fileMenuButton.onClick=[this,showPopup]{juce::PopupMenu menu;menu.addItem(1,"Nouveau projet");menu.addItem(2,"Ouvrir un projet...");menu.addSeparator();menu.addItem(3,"Enregistrer");menu.addItem(4,"Enregistrer sous...");showPopup(fileMenuButton,std::move(menu),[this](int id){if(id==1)newProjectAction();else if(id==2)chooseProjectToOpen();else if(id==3)saveProjectAction();else if(id==4)chooseProjectToSave();});};
         effectsMenuButton.onClick=[this,showPopup]{juce::PopupMenu menu;menu.addItem(1,juce::String::fromUTF8(u8"S\u00e9quenceur de riffs"));menu.addItem(2,juce::String::fromUTF8(u8"Effets audio et vid\u00e9o"));menu.addItem(3,"Looper live MIDI + audio");showPopup(effectsMenuButton,std::move(menu),[this](int id){if(id==1){openRiffEditor(0);}else if(id==2){if(!effectsWindow)effectsWindow=std::make_unique<EffectsWindow>(reverbName,reverbAmountSlider,reverbSizeSlider,reverbStyleBox,reverbLearn,stutterName,stutterAmountSlider,stutterLearn,bpmBox,divisionBox,reverbEnabledButton,delayEnabledButton,delayAmountSlider,chorusEnabledButton,chorusAmountSlider,flangerEnabledButton,flangerAmountSlider);effectsWindow->setVisible(true);effectsWindow->toFront(true);}else if(id==3)openLooperWindow();});};
         settingsMenuButton.onClick=[this,showPopup]{juce::PopupMenu backgrounds,accents,fonts,menu;const char* bgNames[]={"Noir","Anthracite","Bleu nuit","Vert sombre","Prune","Bordeaux","Marine","Ardoise","Brun profond","Gris graphite"};const char* acNames[]={"Vert","Bleu","Violet","Orange","Rouge","Blanc","Cyan","Rose","Jaune","Turquoise","Magenta","Vert citron"};const char* fontNames[]={"Arial","Arial Narrow","Bahnschrift","Calibri","Cambria","Candara","Comic Sans MS","Consolas","Courier New","Franklin Gothic Medium","Georgia","Impact","Lucida Console","Microsoft Sans Serif","Segoe UI","Segoe UI Semibold","Tahoma","Times New Roman","Trebuchet MS","Verdana"};for(int i=0;i<10;++i)backgrounds.addItem(100+i,bgNames[i],true,appearanceBackground.getSelectedId()==i+1);for(int i=0;i<12;++i)accents.addItem(200+i,acNames[i],true,appearanceAccent.getSelectedId()==i+1);for(int i=0;i<20;++i)fonts.addItem(500+i,fontNames[i],true,ReadableLookAndFeel::selectedFontName()==fontNames[i]);menu.addSubMenu("Couleur du fond",backgrounds);menu.addSubMenu("Couleur des traits",accents);menu.addSubMenu(juce::String::fromUTF8(u8"Police d'\u00e9criture"),fonts);juce::PopupMenu pcOctaves;for(int octave=1;octave<=6;++octave)pcOctaves.addItem(400+octave,"Do"+juce::String(octave),true,pcOctaveChoice.getSelectedId()==octave);menu.addSeparator();menu.addSubMenu("Octave du clavier PC",pcOctaves);menu.addItem(300,juce::String::fromUTF8(u8"Clavier PC activ\u00e9"),true,pcKeyboardButton.getToggleState());menu.addSeparator();menu.addItem(301,"Diagnostic encodage Windows / JUCE...");showPopup(settingsMenuButton,std::move(menu),[this](int id){if(id>=100&&id<110)appearanceBackground.setSelectedId(id-99);else if(id>=200&&id<212)appearanceAccent.setSelectedId(id-199);else if(id>=500&&id<520){const char* names[]={"Arial","Arial Narrow","Bahnschrift","Calibri","Cambria","Candara","Comic Sans MS","Consolas","Courier New","Franklin Gothic Medium","Georgia","Impact","Lucida Console","Microsoft Sans Serif","Segoe UI","Segoe UI Semibold","Tahoma","Times New Roman","Trebuchet MS","Verdana"};ReadableLookAndFeel::selectedFontName()=names[id-500];settings->setValue("uiFont",ReadableLookAndFeel::selectedFontName());settings->saveIfNeeded();repaint();for(auto* c:getChildren())c->repaint();timeline.repaint();pinnedWaveform.repaint();}else if(id>=401&&id<=406)pcOctaveChoice.setSelectedId(id-400);else if(id==300)pcKeyboardButton.triggerClick();else if(id==301){if(!encodingDiagnosticWindow){encodingDiagnosticWindow=std::make_unique<juce::DocumentWindow>("Diagnostic encodage",juce::Colour(0xff202020),juce::DocumentWindow::closeButton);encodingDiagnosticWindow->setUsingNativeTitleBar(true);encodingDiagnosticWindow->setContentOwned(new EncodingDiagnosticComponent(),true);encodingDiagnosticWindow->setResizable(false,false);encodingDiagnosticWindow->centreWithSize(620,310);encodingDiagnosticWindow->setVisible(true);}encodingDiagnosticWindow->toFront(true);}});};
         volumeLabel.setText("Volume",juce::dontSendNotification);volumeSlider.setRange(0.0,200.0,1.0);volumeSlider.setTextBoxStyle(juce::Slider::TextBoxRight,false,54,22);volumeSlider.setTextValueSuffix(" %");volumeSlider.setValue(settings->getDoubleValue("masterVolume",100.0),juce::dontSendNotification);state->masterVolume.store((float)(volumeSlider.getValue()/100.0));volumeSlider.onValueChange=[this]{state->masterVolume.store((float)(volumeSlider.getValue()/100.0));settings->setValue("masterVolume",volumeSlider.getValue());settings->saveIfNeeded();};
         newProject.setButtonText("Nouveau projet");newProject.onClick=[this]{newProjectAction();};
        openProject.setButtonText("Ouvrir projet");openProject.onClick=[this]{chooseProjectToOpen();};
        saveProject.setButtonText("Enregistrer");saveProject.onClick=[this]{saveProjectAction();};
        saveAsProject.setButtonText("Enregistrer sous");saveAsProject.onClick=[this]{chooseProjectToSave();};
        effectsButton.setButtonText("Effects");
        appearanceBackground.addItem("Fond : Noir",1);
        appearanceBackground.addItem("Fond : Anthracite",2);
        appearanceBackground.addItem("Fond : Bleu nuit",3);
        appearanceBackground.addItem("Fond : Vert sombre",4);
        appearanceBackground.addItem("Fond : Prune",5);
        appearanceBackground.addItem("Fond : Bordeaux",6);
        appearanceBackground.addItem("Fond : Marine",7);
        appearanceBackground.addItem("Fond : Ardoise",8);
        appearanceBackground.addItem("Fond : Brun profond",9);
        appearanceBackground.addItem("Fond : Gris graphite",10);
        appearanceAccent.addItem("Traits : Vert",1);
        appearanceAccent.addItem("Traits : Bleu",2);
        appearanceAccent.addItem("Traits : Violet",3);
        appearanceAccent.addItem("Traits : Orange",4);
        appearanceAccent.addItem("Traits : Rouge",5);
        appearanceAccent.addItem("Traits : Blanc",6);
        appearanceAccent.addItem("Traits : Cyan",7);
        appearanceAccent.addItem("Traits : Rose",8);
        appearanceAccent.addItem("Traits : Jaune",9);
        appearanceAccent.addItem("Traits : Turquoise",10);
        appearanceAccent.addItem("Traits : Magenta",11);
        appearanceAccent.addItem("Traits : Vert citron",12);
        appearanceBackground.setSelectedId(settings->getIntValue("appearanceBackground",1),juce::dontSendNotification);
        appearanceAccent.setSelectedId(settings->getIntValue("appearanceAccent",1),juce::dontSendNotification);
        appearanceBackground.onChange=[this]{applyAppearance();};
        appearanceAccent.onChange=[this]{applyAppearance();};
        pcKeyboardButton.setButtonText("Clavier PC : OFF");
        pcKeyboardButton.setClickingTogglesState(true);
        pcKeyboardButton.setTooltip(juce::String::fromUTF8(u8"Active le clavier du PC comme clavier MIDI. AZERTY : Q Z S E D F T G Y H U J pour une octave chromatique. Plusieurs touches peuvent \u00eatre tenues ensemble."));
        pcKeyboardButton.onClick=[this]{
            const bool enabled=pcKeyboardButton.getToggleState();
            pcKeyboardButton.setButtonText(enabled?"Clavier PC : ON":"Clavier PC : OFF");
            if(!enabled)releasePcKeys();
            grabKeyboardFocus();
        };
        for(int octave=1;octave<=6;++octave)pcOctaveChoice.addItem("PC Do"+juce::String(octave),octave);
        pcOctaveChoice.setSelectedId(settings->getIntValue("pcKeyboardOctave",1),juce::dontSendNotification);
        pcOctaveChoice.onChange=[this]{settings->setValue("pcKeyboardOctave",pcOctaveChoice.getSelectedId());settings->saveIfNeeded();};
        effectsButton.onClick=[this]{
            if(!effectsWindow) effectsWindow=std::make_unique<EffectsWindow>(
                reverbName,reverbAmountSlider,reverbSizeSlider,reverbStyleBox,reverbLearn,
                stutterName,stutterAmountSlider,stutterLearn,bpmBox,divisionBox,
                reverbEnabledButton,delayEnabledButton,delayAmountSlider,chorusEnabledButton,chorusAmountSlider,flangerEnabledButton,flangerAmountSlider);
            effectsWindow->setVisible(true);
            effectsWindow->toFront(true);
        };
        riffButton.setButtonText(juce::String::fromUTF8(u8"S\u00e9quenceur de riffs"));
        arrangementTimeline.onOpenRiff=[this](int track){openRiffEditor(track);};
        arrangementTimeline.onTransportPlay=[this]{if(!state->riffPaused.exchange(false))state->riffResetCounter.fetch_add(1);state->riffPlaying.store(true);};
        arrangementTimeline.onTransportPause=[this]{state->riffPaused.store(true);};
        arrangementTimeline.onTransportStop=[this]{state->riffPaused.store(false);state->riffPlaying.store(false);state->riffResetCounter.fetch_add(1);};
        arrangementTimeline.onPanic=[this]{state->riffPaused.store(false);state->riffPlaying.store(false);state->riffResetCounter.fetch_add(1);if(outputWindow)outputWindow->panic();};
        arrangementTimeline.onChanged=[this]{markProjectDirty();};
        riffButton.onClick=[this]{openRiffEditor(0);};
        for(auto* b:{&newProject,&openProject,&saveProject,&saveAsProject,&openVideo,&play,&pause,&stop,&panicButton,&addMarker,&eraseMarker,&autoMarkerButton,&clearAllMarkersButton,&undoMarkersButton,&redoMarkersButton,&refresh,&outputButton,&audioOutputButton,&preloadClipButton,&preloadAllButton}) {
            b->setColour(juce::TextButton::buttonColourId,juce::Colour(0xff101610));
            b->setColour(juce::TextButton::buttonOnColourId,juce::Colour(0xff39ff14).withAlpha(0.22f));
            b->setColour(juce::TextButton::textColourOffId,juce::Colour(0xfff4fff2));
            b->setColour(juce::TextButton::textColourOnId,juce::Colour(0xff39ff14));
        }
        for(auto* box:{&noteChoice,&clipDurationChoice,&inputBox,&outputBox,&octaveChoice,&detectionSensitivity,&videoFadeDurationChoice,&audioFadeDurationChoice}) {
            box->setColour(juce::ComboBox::backgroundColourId,juce::Colour(0xff101610));
            box->setColour(juce::ComboBox::textColourId,juce::Colour(0xfff4fff2));
            box->setColour(juce::ComboBox::outlineColourId,juce::Colour(0xff39ff14).withAlpha(0.8f));
            box->setColour(juce::ComboBox::arrowColourId,juce::Colour(0xff39ff14));
        }
        addAndMakeVisible(inputLabel);addAndMakeVisible(outputLabel);addAndMakeVisible(inputBox);addAndMakeVisible(outputBox);addAndMakeVisible(refresh);addAndMakeVisible(detectionMode);
        
        
        
        
        reverbName.setText(juce::String::fromUTF8(u8"R\u00c9VERB"),juce::dontSendNotification);
         reverbEnabledButton.setButtonText(juce::String::fromUTF8(u8"Activer la r\u00e9verb\u00e9ration"));
         delayEnabledButton.setButtonText(juce::String::fromUTF8(u8"Delay | r\u00e9p\u00e9tition"));
         chorusEnabledButton.setButtonText(juce::String::fromUTF8(u8"Chorus | \u00e9paississement"));
         flangerEnabledButton.setButtonText("Flanger | balayage");
         reverbEnabledButton.setToggleState(settings->getBoolValue("reverbEnabled",false),juce::dontSendNotification);
         delayEnabledButton.setToggleState(settings->getBoolValue("delayEnabled",false),juce::dontSendNotification);
         chorusEnabledButton.setToggleState(settings->getBoolValue("chorusEnabled",false),juce::dontSendNotification);
         flangerEnabledButton.setToggleState(settings->getBoolValue("flangerEnabled",false),juce::dontSendNotification);
         state->reverbEnabled.store(reverbEnabledButton.getToggleState());
         state->delayEnabled.store(delayEnabledButton.getToggleState());
         state->chorusEnabled.store(chorusEnabledButton.getToggleState());
         state->flangerEnabled.store(flangerEnabledButton.getToggleState());
         for(auto* slider:{&delayAmountSlider,&chorusAmountSlider,&flangerAmountSlider}) {
             slider->setRange(0.0,1.0,0.01);
             slider->setTextBoxStyle(juce::Slider::TextBoxRight,false,42,18);
         }
         delayAmountSlider.setValue(settings->getDoubleValue("delayAmount",0.30),juce::dontSendNotification);
         chorusAmountSlider.setValue(settings->getDoubleValue("chorusAmount",0.25),juce::dontSendNotification);
         flangerAmountSlider.setValue(settings->getDoubleValue("flangerAmount",0.25),juce::dontSendNotification);
         state->delayAmount.store((float)delayAmountSlider.getValue());
         state->chorusAmount.store((float)chorusAmountSlider.getValue());
         state->flangerAmount.store((float)flangerAmountSlider.getValue());
         auto bindEffectToggle=[this](juce::ToggleButton& button,std::atomic<bool>& value,const juce::String& key) {
             button.onClick=[this,&button,&value,key] {
                 value.store(button.getToggleState());
                 settings->setValue(key,button.getToggleState());
                 settings->saveIfNeeded();
             };
         };
         bindEffectToggle(reverbEnabledButton,state->reverbEnabled,"reverbEnabled");
         bindEffectToggle(delayEnabledButton,state->delayEnabled,"delayEnabled");
         bindEffectToggle(chorusEnabledButton,state->chorusEnabled,"chorusEnabled");
         bindEffectToggle(flangerEnabledButton,state->flangerEnabled,"flangerEnabled");
         delayAmountSlider.onValueChange=[this]{state->delayAmount.store((float)delayAmountSlider.getValue());settings->setValue("delayAmount",delayAmountSlider.getValue());settings->saveIfNeeded();};
         chorusAmountSlider.onValueChange=[this]{state->chorusAmount.store((float)chorusAmountSlider.getValue());settings->setValue("chorusAmount",chorusAmountSlider.getValue());settings->saveIfNeeded();};
         flangerAmountSlider.onValueChange=[this]{state->flangerAmount.store((float)flangerAmountSlider.getValue());settings->setValue("flangerAmount",flangerAmountSlider.getValue());settings->saveIfNeeded();};
        reverbSizeSlider.setRange(0.0,1.0,0.01); reverbSizeSlider.setTextBoxStyle(juce::Slider::TextBoxRight,false,42,18); reverbSizeSlider.setValue(settings->getDoubleValue("reverbSize",0.5),juce::dontSendNotification); state->reverbSize.store((float)reverbSizeSlider.getValue());
        reverbStyleBox.addItem("Room",1); reverbStyleBox.addItem("Hall",2); reverbStyleBox.addItem("Space",3); reverbStyleBox.setSelectedId(settings->getIntValue("reverbStyle",1),juce::dontSendNotification); state->reverbStyle.store(reverbStyleBox.getSelectedId()-1);
        stutterName.setText("VOLUME RYTHMIQUE",juce::dontSendNotification);
        reverbLearn.setButtonText("Apprendre MIDI"); stutterLearn.setButtonText("Apprendre MIDI");
        for(auto* b:{&reverbLearn,&stutterLearn}) b->setTooltip(juce::String::fromUTF8(u8"Clic gauche : apprendre un potentiom\u00e8tre. Clic droit : d\u00e9sassigner."));
        reverbAmountSlider.setRange(0.0,1.0,0.01); stutterAmountSlider.setRange(0.0,1.0,0.01);
        reverbAmountSlider.setTextBoxStyle(juce::Slider::TextBoxRight,false,42,18);
        stutterAmountSlider.setTextBoxStyle(juce::Slider::TextBoxRight,false,42,18);
        reverbAmountSlider.setValue(settings->getDoubleValue("reverbAmount",0.0),juce::dontSendNotification);
        stutterAmountSlider.setValue(settings->getDoubleValue("stutterAmount",0.0),juce::dontSendNotification);
        state->reverbAmount.store((float)reverbAmountSlider.getValue());
        state->stutterAmount.store((float)stutterAmountSlider.getValue());
        state->reverbCC.store(settings->getIntValue("reverbCC",-1));
        state->stutterCC.store(settings->getIntValue("stutterCC",-1));
        state->bpm.store((float)settings->getDoubleValue("audioBpm",120.0));
        state->beatDivision.store(settings->getIntValue("beatDivision",4));
        bpmBox.addItem("80 BPM",80); bpmBox.addItem("90 BPM",90); bpmBox.addItem("100 BPM",100);
        bpmBox.addItem("110 BPM",110); bpmBox.addItem("120 BPM",120); bpmBox.addItem("125 BPM",125);
        bpmBox.addItem("130 BPM",130); bpmBox.addItem("140 BPM",140); bpmBox.addItem("150 BPM",150);
        bpmBox.addItem("160 BPM",160); bpmBox.addItem("170 BPM",170); bpmBox.addItem("180 BPM",180);
        bpmBox.addItem("200 BPM",200); bpmBox.addItem("220 BPM",220); bpmBox.addItem("240 BPM",240);
        bpmBox.setEditableText(true); bpmBox.setText(juce::String((int)state->bpm.load())+" BPM",juce::dontSendNotification);
        divisionBox.addItem("1/4",1); divisionBox.addItem("1/8",2); divisionBox.addItem("1/16",4); divisionBox.addItem("1/32",8);
        divisionBox.setSelectedId(state->beatDivision.load(),juce::dontSendNotification);
        reverbAmountSlider.onValueChange=[this]{state->reverbAmount.store((float)reverbAmountSlider.getValue());settings->setValue("reverbAmount",reverbAmountSlider.getValue());settings->saveIfNeeded();};
        reverbSizeSlider.onValueChange=[this]{state->reverbSize.store((float)reverbSizeSlider.getValue());settings->setValue("reverbSize",reverbSizeSlider.getValue());settings->saveIfNeeded();};
        reverbStyleBox.onChange=[this]{int v=reverbStyleBox.getSelectedId();if(v>0){state->reverbStyle.store(v-1);settings->setValue("reverbStyle",v);settings->saveIfNeeded();}};
        stutterAmountSlider.onValueChange=[this]{state->stutterAmount.store((float)stutterAmountSlider.getValue());settings->setValue("stutterAmount",stutterAmountSlider.getValue());settings->saveIfNeeded();};
        bpmBox.onChange=[this]{int v=bpmBox.getSelectedId();if(v<=0)v=bpmBox.getText().retainCharacters("0123456789").getIntValue();v=juce::jlimit(40,240,v);state->bpm.store((float)v);settings->setValue("audioBpm",v);settings->saveIfNeeded();};
        divisionBox.onChange=[this]{int v=divisionBox.getSelectedId();if(v>0){state->beatDivision.store(v);settings->setValue("beatDivision",v);settings->saveIfNeeded();}};
        reverbLearn.onClick=[this]{const juce::ScopedLock sl(state->lock);state->learnAudioEffect=0;videoStatus.setText(juce::String::fromUTF8(u8"Tourne le potentiom\u00e8tre pour doser la r\u00e9verb\u00e9ration."),juce::dontSendNotification);};
        stutterLearn.onClick=[this]{const juce::ScopedLock sl(state->lock);state->learnAudioEffect=1;videoStatus.setText(juce::String::fromUTF8(u8"Tourne le potentiom\u00e8tre pour doser l'effet rythmique."),juce::dontSendNotification);};
        reverbLearn.rightClicked=[this]{state->reverbCC.store(-1);{const juce::ScopedLock sl(state->lock);if(state->learnAudioEffect==0)state->learnAudioEffect=-1;}settings->setValue("reverbCC",-1);settings->saveIfNeeded();videoStatus.setText(juce::String::fromUTF8(u8"MIDI r\u00e9verb\u00e9ration d\u00e9sassign\u00e9."),juce::dontSendNotification);};
        stutterLearn.rightClicked=[this]{state->stutterCC.store(-1);{const juce::ScopedLock sl(state->lock);if(state->learnAudioEffect==1)state->learnAudioEffect=-1;}settings->setValue("stutterCC",-1);settings->saveIfNeeded();videoStatus.setText(juce::String::fromUTF8(u8"MIDI GrossBeat d\u00e9sassign\u00e9."),juce::dontSendNotification);};
        reverbName.setColour(juce::Label::textColourId,juce::Colour(0xffd8ffd1));
        stutterName.setColour(juce::Label::textColourId,juce::Colour(0xffd8ffd1));
        for(int i=0;i<EffectCount;++i)
            state->effectCC[(size_t)i] = settings->getIntValue("effectCC"+juce::String(SavedEffectIds[(size_t)i]),-1);
        static const juce::String effectNames[EffectCount] = {
            "Noir et blanc","Glitch visuel","Pixelisation","Stutter",
            juce::String::fromUTF8(u8"D\u00e9calage RGB"),"VHS / Scanlines","Changement de teinte","Rotation",
            "Miroir",juce::String::fromUTF8(u8"\u00c9cho vid\u00e9o"),"Zoom","Stutter chaotique"
        };
        for(int i=0;i<EffectCount;++i) {
            addAndMakeVisible(effectNameLabels[(size_t)i]);
            addAndMakeVisible(effectLearnButtons[(size_t)i]);
            effectNameLabels[(size_t)i].setText(effectNames[i],juce::dontSendNotification);
            effectNameLabels[(size_t)i].setColour(juce::Label::textColourId,juce::Colour(0xffd8ffd1));
            effectLearnButtons[(size_t)i].setButtonText("Apprendre MIDI");
            effectLearnButtons[(size_t)i].onClick=[this,i] {
                {const juce::ScopedLock sl(state->lock);state->learnEffect=i;}
                updateEffectControlText();
                videoStatus.setText(juce::String::fromUTF8(u8"Tourne le potentiom\u00e8tre pour l'associer. Clic droit : d\u00e9sassigner."),juce::dontSendNotification);
            };
            effectLearnButtons[(size_t)i].setTooltip(juce::String::fromUTF8(u8"Clic gauche : apprendre un potentiom\u00e8tre MIDI. Clic droit : supprimer l'assignation."));
            effectLearnButtons[(size_t)i].rightClicked=[this,i] {
                {const juce::ScopedLock sl(state->lock);state->effectCC[(size_t)i]=-1;state->effectValues[(size_t)i]=0.0f;if(state->learnEffect==i)state->learnEffect=-1;}
                settings->setValue("effectCC"+juce::String(SavedEffectIds[(size_t)i]),-1);settings->saveIfNeeded();
                updateEffectControlText();videoStatus.setText(juce::String::fromUTF8(u8"Assignation MIDI supprim\u00e9e pour cet effet."),juce::dontSendNotification);
            };
        }
        updateEffectControlText();
        addAndMakeVisible(outputButton);addAndMakeVisible(audioOutputButton);
        addAndMakeVisible(localMuteButton);
        addAndMakeVisible(videoReleaseButton); addAndMakeVisible(videoFadeDurationChoice);
        addAndMakeVisible(audioReleaseButton); addAndMakeVisible(audioFadeDurationChoice);
        const bool legacyFade=settings->getBoolValue("fadeOnNoteOff",false);
        const int legacyDuration=juce::jlimit(10,5000,settings->getIntValue("fadeDurationMs",300));
        state->fadeVideoOnNoteOff=settings->getBoolValue("fadeVideoOnNoteOff",legacyFade);
        state->fadeVideoDurationMs=juce::jlimit(10,5000,settings->getIntValue("fadeVideoDurationMs",legacyDuration));
        state->fadeAudioOnNoteOff=settings->getBoolValue("fadeAudioOnNoteOff",legacyFade);
        state->fadeAudioDurationMs=juce::jlimit(10,5000,settings->getIntValue("fadeAudioDurationMs",legacyDuration));
        auto addFadeDurations=[](juce::ComboBox& box) {
            box.addItem("50 ms",50); box.addItem("100 ms",100); box.addItem("200 ms",200);
            box.addItem("300 ms",300); box.addItem("500 ms",500); box.addItem("750 ms",750);
            box.addItem("1 s",1000); box.addItem("1,5 s",1500); box.addItem("3 s",3000); box.addItem("5 s",5000);
        };
        addFadeDurations(videoFadeDurationChoice); addFadeDurations(audioFadeDurationChoice);
        videoFadeDurationChoice.setSelectedId(state->fadeVideoDurationMs,juce::dontSendNotification);
        audioFadeDurationChoice.setSelectedId(state->fadeAudioDurationMs,juce::dontSendNotification);
        videoFadeDurationChoice.onChange=[this]{const int ms=videoFadeDurationChoice.getSelectedId();{const juce::ScopedLock sl(state->lock);state->fadeVideoDurationMs=ms;}settings->setValue("fadeVideoDurationMs",ms);settings->saveIfNeeded();};
        audioFadeDurationChoice.onChange=[this]{const int ms=audioFadeDurationChoice.getSelectedId();{const juce::ScopedLock sl(state->lock);state->fadeAudioDurationMs=ms;}settings->setValue("fadeAudioDurationMs",ms);settings->saveIfNeeded();};
        auto updateReleaseButtons=[this] {
            videoReleaseButton.setButtonText(state->fadeVideoOnNoteOff?juce::String::fromUTF8(u8"Vid\u00e9o : fondu activ\u00e9"):juce::String::fromUTF8(u8"Vid\u00e9o : arr\u00eat net"));
            audioReleaseButton.setButtonText(state->fadeAudioOnNoteOff?juce::String::fromUTF8(u8"Audio : fondu activ\u00e9"):juce::String::fromUTF8(u8"Audio : arr\u00eat net"));
        };
        updateReleaseButtons();
        videoReleaseButton.onClick=[this,updateReleaseButtons]{{const juce::ScopedLock sl(state->lock);state->fadeVideoOnNoteOff=!state->fadeVideoOnNoteOff;}settings->setValue("fadeVideoOnNoteOff",state->fadeVideoOnNoteOff);settings->saveIfNeeded();updateReleaseButtons();};
        audioReleaseButton.onClick=[this,updateReleaseButtons]{{const juce::ScopedLock sl(state->lock);state->fadeAudioOnNoteOff=!state->fadeAudioOnNoteOff;}settings->setValue("fadeAudioOnNoteOff",state->fadeAudioOnNoteOff);settings->saveIfNeeded();updateReleaseButtons();};
         localMuteButton.setButtonText(juce::String::fromUTF8(u8"Mute audio d\u00e9sactiv\u00e9"));localMuteButton.setClickingTogglesState(true);
        localMuteButton.onClick=[this]{const bool muted=localMuteButton.getToggleState();localMuteButton.setButtonText(muted?juce::String::fromUTF8(u8"Mute audio activ\u00e9"):juce::String::fromUTF8(u8"Mute audio d\u00e9sactiv\u00e9"));if(outputWindow)outputWindow->setOutputMuted(muted);};
        openVideo.setButtonText(juce::String::fromUTF8(u8"Ouvrir une vid\u00e9o"));openVideo.onClick=[this]{chooseVideo();};
        addVideoTrackButton.setButtonText("Ajouter piste video");

        addVideoTrackButton.onClick=[this]{
            chooser=std::make_unique<juce::FileChooser>("Ajouter une piste video",juce::File{},"*.mp4;*.mkv;*.mov;*.avi;*.webm;*.wmv");
            chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[this](const juce::FileChooser& fc){
                const auto file=fc.getResult();
                if(file.existsAsFile()&&!videoView->addVideoTrack(file))
                    juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,"Video","Impossible de charger cette piste video.");
                else if(file.existsAsFile()){videoStatus.setText("Pistes video : "+juce::String(videoView->videoTrackCount()),juce::dontSendNotification);markProjectDirty();arrangementTimeline.repaint();refreshMarkerVideoChoices();}
            });
        };
        play.setButtonText("PLAY");play.onClick=[this]{ensureOutputWindow();outputWindow->setVisible(true);outputWindow->toFront(true);auto result=outputWindow->playVideo();videoStatus.setText(result,juce::dontSendNotification);};
         pause.setButtonText("PAUSE");pause.onClick=[this]{if(outputWindow){outputWindow->pauseVideo();videoStatus.setText("Lecture en pause",juce::dontSendNotification);}};
         stop.setButtonText("STOP");stop.onClick=[this]{if(outputWindow){outputWindow->stopVideo();videoStatus.setText(juce::String::fromUTF8(u8"Lecture arr\u00eat\u00e9e"),juce::dontSendNotification);}};
        panicButton.setButtonText("PANIC");panicButton.setTooltip(juce::String::fromUTF8(u8"Arr\u00eat imm\u00e9diat du son, de la vid\u00e9o et des d\u00e9clenchements en attente."));panicButton.onClick=[this]{if(outputWindow)outputWindow->panic();{const juce::ScopedLock sl(state->lock);state->pendingTriggers.clear();state->pendingNoteOffs.clear();}videoStatus.setText(juce::String::fromUTF8(u8"PANIC : son et vid\u00e9o arr\u00eat\u00e9s"),juce::dontSendNotification);};
        addMarker.setButtonText(juce::String::fromUTF8(u8"Ajouter un rep\u00e8re \u00e0 la position"));addMarker.onClick=[this]{addCurrentMarker();};
        autoMarkerButton.setButtonText(juce::String::fromUTF8(u8"D\u00e9tecter / compl\u00e9ter"));autoMarkerButton.onClick=[this]{startWaveformAnalysis(true);};
         clearAllMarkersButton.setButtonText(juce::String::fromUTF8(u8"Effacer toutes les d\u00e9tections"));clearAllMarkersButton.onClick=[this]{clearAllDetectedMarkers();};
         undoMarkersButton.setButtonText("Annuler");undoMarkersButton.onClick=[this]{undoMarkerChange();};
         redoMarkersButton.setButtonText(juce::String::fromUTF8(u8"R\u00e9tablir"));redoMarkersButton.onClick=[this]{redoMarkerChange();};
        detectionMode.addItem(juce::String::fromUTF8(u8"D\u00e9but de mont\u00e9e"),1);detectionMode.addItem("Pics forts",2);detectionMode.addItem("Notes / syllabes",3);detectionMode.setSelectedId(settings->getIntValue("detectionMode",1),juce::dontSendNotification);
        detectionMode.onChange=[this]{settings->setValue("detectionMode",detectionMode.getSelectedId());settings->saveIfNeeded();};
        for(int level=1;level<=10;++level)detectionSensitivity.addItem(juce::String(level),level);
        detectionSensitivity.setSelectedId(juce::jlimit(1,10,settings->getIntValue("detectionSensitivity",4)),juce::dontSendNotification);
        detectionSensitivity.onChange=[this]{settings->setValue("detectionSensitivity",detectionSensitivity.getSelectedId());settings->saveIfNeeded();};
        eraseMarker.setButtonText(juce::String::fromUTF8(u8"Gomme d\u00e9sactiv\u00e9e"));eraseMarker.setClickingTogglesState(true);eraseMarker.onClick=[this]{bool on=eraseMarker.getToggleState();eraseMarker.setButtonText(on?juce::String::fromUTF8(u8"Gomme activ\u00e9e : cliquer un rep\u00e8re"):juce::String::fromUTF8(u8"Gomme d\u00e9sactiv\u00e9e"));timeline.setEraseMode(on);};
        for(int i=0;i<4;++i){markerVideoButtons[(size_t)i].setClickingTogglesState(false);markerVideoButtons[(size_t)i].onClick=[this,i]{selectMarkerVideo(i);};}
        markerPreviewPlay.setButtonText("LECTURE");markerPreviewPlay.onClick=[this]{videoView->playSelectedVideo();};
        markerPreviewPause.setButtonText("PAUSE");markerPreviewPause.onClick=[this]{videoView->pauseSelectedVideo();};
        markerPreviewStop.setButtonText("STOP");markerPreviewStop.onClick=[this]{videoView->stopSelectedVideo();{const juce::ScopedLock sl(state->lock);state->playhead=0.0;}timeline.repaint();};
        compactMarkersButton.setButtonText("Regrouper les marqueurs");
        compactMarkersButton.setTooltip("Réattribue les notes occupées aux touches consécutives à partir de Do1, sans modifier les temps des marqueurs.");
        compactMarkersButton.onClick=[this]{compactMarkerNotes();};
        rebuildNoteChoice();
        noteChoice.setSelectedId(1,juce::dontSendNotification);
        for(int octaves=1;octaves<=MaxOctaves;++octaves) octaveChoice.addItem(juce::String(octaves)+" octave"+(octaves==1?"":"s"),octaves);
        octaveChoice.setSelectedId(state->octaveCount);
        octaveChoice.onChange=[this]{changeOctaveCount(octaveChoice.getSelectedId());};
        // Short clip lengths are useful for fast, percussive MIDI-triggered visuals.
        clipDurationChoice.addItem("Clip 0.2 s", 20);
        clipDurationChoice.addItem("Clip 0.5 s", 50);
        for(int seconds=1;seconds<=8;++seconds)
            clipDurationChoice.addItem("Clip " + juce::String(seconds) + " s", seconds * 100);
        clipDurationChoice.setSelectedId(juce::roundToInt(clipDuration * 100.0), juce::dontSendNotification);
        clipDurationChoice.onChange=[this]{
            clipDuration = (double) clipDurationChoice.getSelectedId() / 100.0;
            if(outputWindow) outputWindow->setPreviewDuration(clipDuration);
            settings->setValue("clipDuration", clipDuration);
            settings->saveIfNeeded();
            cancelPreload(juce::String::fromUTF8(u8"Dur\u00e9e modifi\u00e9e. Pr\u00e9charge \u00e0 nouveau les clips n\u00e9cessaires."));
            if(outputWindow) outputWindow->clearPreparedClips();
            markProjectDirty();
        };
        preloadClipButton.setButtonText(juce::String::fromUTF8(u8"Pr\u00e9charger la note s\u00e9lectionn\u00e9e"));
        preloadClipButton.onClick=[this]{batchPreloadActive=false;batchPreloadNotes.clear();startSelectedClipPreload(false);};
        preloadAllButton.setButtonText(juce::String::fromUTF8(u8"Pr\u00e9charger toutes les notes"));
        preloadAllButton.onClick=[this]{startAllClipsPreload();};
        unloadAllButton.setButtonText(juce::String::fromUTF8(u8"D\u00e9charger toutes les notes"));
        unloadAllButton.setTooltip(juce::String::fromUTF8(u8"Annule le pr\u00e9chargement en cours et lib\u00e8re tous les clips vid\u00e9o et audio charg\u00e9s en m\u00e9moire."));
        unloadAllButton.onClick=[this]{
            cancelPreload(juce::String::fromUTF8(u8"D\u00e9chargement global : toutes les notes ont \u00e9t\u00e9 lib\u00e9r\u00e9es."));
            if(outputWindow)outputWindow->clearPreparedClips();
            videoStatus.setText(juce::String::fromUTF8(u8"Tous les clips pr\u00e9charg\u00e9s ont \u00e9t\u00e9 d\u00e9charg\u00e9s. Les marqueurs sont conserv\u00e9s."),juce::dontSendNotification);
        };
        preloadProgressBar.setColour(juce::ProgressBar::backgroundColourId,juce::Colour(0xff101610));
        preloadProgressBar.setColour(juce::ProgressBar::foregroundColourId,ReadableLookAndFeel::neon());
        preloadStatusLabel.setColour(juce::Label::textColourId,juce::Colour(0xffd8ffd1));
        preloadStatusLabel.setText(juce::String::fromUTF8(u8"Choisis une note, place son marqueur, puis pr\u00e9charge manuellement."),juce::dontSendNotification);
        noteChoice.onChange=[this]{updatePreloadSelectionText();timeline.focusMarker(noteChoice.getSelectedId()-1);pinnedWaveform.repaint();};
        timeline.changed=[this](int noteIndex){saveMarkers(noteIndex);};
        timeline.viewChanged=[this]{pinnedWaveform.repaint();};
        timeline.seeked=[this](double t){videoView->seekSelectedVideo(t);if(!videoView->selectedVideoIsPlaying())videoView->previewTimelineAudio(t);};
        timeline.previewStopped=[this]{};
        timeline.analysisRangeChanged=[this](double a,double b){videoStatus.setText(juce::String::fromUTF8(u8"Zone d\u2019analyse s\u00e9lectionn\u00e9e : ")+juce::String(a,2)+juce::String::fromUTF8(u8" \u00e0 ")+juce::String(b,2)+juce::String::fromUTF8(u8" s. La prochaine d\u00e9tection sera limit\u00e9e \u00e0 cette plage."),juce::dontSendNotification);};
        inputLabel.setText(juce::String::fromUTF8(u8"Entr\u00e9e MIDI"),juce::dontSendNotification);outputLabel.setText("Sortie MIDI (loopMIDI)",juce::dontSendNotification);

        refresh.setButtonText("Actualiser");refresh.onClick=[this]{refreshMidi();};inputBox.onChange=[this]{selectInput();};outputBox.onChange=[this]{selectOutput();};
        outputButton.setButtonText(juce::String::fromUTF8(u8"Ouvrir la sortie vid\u00e9o OBS"));outputButton.onClick=[this]{ensureOutputWindow();outputWindow->setVisible(true);outputWindow->toFront(true);};
        audioOutputButton.setButtonText("Configurer la sortie audio");audioOutputButton.onClick=[this]{ensureOutputWindow();outputWindow->configureAudio();};
        applyAppearance();
        refreshMidi();ensureOutputWindow();resetMarkerHistory();setSize(1920,1080);
        auto recovery=recoveryProjectFile();
        bool restoredProject = false;
        if(recovery.existsAsFile() && recovery.getSize()>0) {
            loadProjectFile(recovery);
            restoredProject = true;
        } else {
            auto last=settings->getValue("lastProject");
            if(last.isNotEmpty() && juce::File(last).existsAsFile()) {
                loadProjectFile(juce::File(last));
                restoredProject = true;
            }
        }
        // Fall back to the last selected video only when there is no project to restore.
        if(!restoredProject && path.isNotEmpty()) {
            juce::File f(path);
            if(f.existsAsFile()) loadVideo(f);
        }
        startTimerHz(60);
    }
    ~MainView() override {looperWindow.reset();markerEditorWindow.reset();releasePcKeys();removeKeyListener(this);cancelPreload("Fermeture du logiciel.");for(auto& window:riffWindows)window.reset();if(outputWindow)outputWindow->detachVideo();outputWindow.reset();videoView.reset();setLookAndFeel(nullptr);if(settings)settings->saveIfNeeded();}
    void paint(juce::Graphics& g) override {
        g.fillAll(ReadableLookAndFeel::background());
        g.setColour(ReadableLookAndFeel::neon());
        g.setFont(ReadableLookAndFeel::uiFont(22.0f, juce::Font::bold));
        g.drawText("MIDI PLAYER 4.2",24,12,getWidth()-48,30,juce::Justification::centredLeft);
        g.setColour(ReadableLookAndFeel::white());
        g.setFont(ReadableLookAndFeel::uiFont(13.0f));
        g.drawText(juce::String::fromUTF8(u8"D\u00e9part Do1 | Les notes sont affich\u00e9es \u00e0 gauche de chaque piste. Teste un marqueur avant de le pr\u00e9charger."),24,42,getWidth()-48,22,juce::Justification::centredLeft);
    }
    void setWaveformData(std::vector<float> p) { timeline.setWaveform(std::move(p)); pinnedWaveform.repaint(); }
    void updateEffectControlText() {
        static const juce::String shortNames[EffectCount] = {
            "N&B","Glitch","Pixels","Stutter","RGB","VHS",
            "Teinte","Rotation","Miroir",juce::String::fromUTF8(u8"\u00c9cho"),"Zoom","Stutter chaotique"
        };
        const juce::ScopedLock sl(state->lock);
        for(int i=0;i<EffectCount;++i) {
            const int cc=state->effectCC[(size_t)i];
            const int percent=(int)std::round(state->effectValues[(size_t)i]*100.0f);
            effectLearnButtons[(size_t)i].setButtonText(
                (state->learnEffect==i ? "Tourne un pot..." : "CC "+(cc<0?juce::String("--"):juce::String(cc))
                 +"  |  "+juce::String(percent)+"%"));
            effectNameLabels[(size_t)i].setText(juce::String(shortNames[i])+"  "+juce::String(percent)+"%",juce::dontSendNotification);
        }
    }

    void applyAppearance() {
        const std::array<juce::Colour,10> backgrounds{{
            juce::Colour(0xff050705),juce::Colour(0xff20242a),juce::Colour(0xff101a2d),
            juce::Colour(0xff102018),juce::Colour(0xff24162a),juce::Colour(0xff2a111b),
            juce::Colour(0xff101d32),juce::Colour(0xff202832),juce::Colour(0xff21180f),
            juce::Colour(0xff292929)}};
        const std::array<juce::Colour,12> accents{{
            juce::Colour(0xff39ff14),juce::Colour(0xff28a9ff),juce::Colour(0xffbd83ff),
            juce::Colour(0xffffa52e),juce::Colour(0xffff4b55),juce::Colour(0xfff4fff2),
            juce::Colour(0xff00e5ff),juce::Colour(0xffff65b5),juce::Colour(0xffffdf3f),
            juce::Colour(0xff35e0b5),juce::Colour(0xffff38d1),juce::Colour(0xffb7ff3c)}};
        const int bg=juce::jlimit(1,10,appearanceBackground.getSelectedId());
        const int ac=juce::jlimit(1,12,appearanceAccent.getSelectedId());
        ReadableLookAndFeel::setPalette(backgrounds[(size_t)(bg-1)],accents[(size_t)(ac-1)]);
        settings->setValue("appearanceBackground",bg);
        settings->setValue("appearanceAccent",ac);
        settings->saveIfNeeded();
        readableLookAndFeel.setColour(juce::ResizableWindow::backgroundColourId,ReadableLookAndFeel::background());
        readableLookAndFeel.setColour(juce::DocumentWindow::backgroundColourId,ReadableLookAndFeel::background());
        readableLookAndFeel.setColour(juce::TextButton::buttonColourId,ReadableLookAndFeel::panel());
        readableLookAndFeel.setColour(juce::TextButton::buttonOnColourId,ReadableLookAndFeel::neon().withAlpha(0.22f));
        readableLookAndFeel.setColour(juce::ComboBox::backgroundColourId,ReadableLookAndFeel::panel());
        readableLookAndFeel.setColour(juce::ComboBox::outlineColourId,ReadableLookAndFeel::neon().withAlpha(0.8f));
        readableLookAndFeel.setColour(juce::ComboBox::arrowColourId,ReadableLookAndFeel::neon());
        readableLookAndFeel.setColour(juce::PopupMenu::backgroundColourId,ReadableLookAndFeel::background());
        readableLookAndFeel.setColour(juce::PopupMenu::highlightedBackgroundColourId,ReadableLookAndFeel::neon());
        auto setButtonPalette = [this](juce::Button& b) {
            b.setColour(juce::TextButton::buttonColourId,ReadableLookAndFeel::panel());
            b.setColour(juce::TextButton::buttonOnColourId,ReadableLookAndFeel::neon().withAlpha(0.22f));
            b.setColour(juce::TextButton::textColourOffId,ReadableLookAndFeel::white());
            b.setColour(juce::TextButton::textColourOnId,ReadableLookAndFeel::neon());
        };
        setButtonPalette(fileMenuButton); setButtonPalette(effectsMenuButton); setButtonPalette(settingsMenuButton);
        timelineViewport.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId,ReadableLookAndFeel::neon());
        timelineViewport.getVerticalScrollBar().setColour(juce::ScrollBar::trackColourId,ReadableLookAndFeel::panel());
        timelineViewport.getVerticalScrollBar().setColour(juce::ScrollBar::backgroundColourId,ReadableLookAndFeel::background());
        timelineViewport.getHorizontalScrollBar().setColour(juce::ScrollBar::thumbColourId,ReadableLookAndFeel::neon());
        timelineViewport.getHorizontalScrollBar().setColour(juce::ScrollBar::trackColourId,ReadableLookAndFeel::panel());
        timelineViewport.getHorizontalScrollBar().setColour(juce::ScrollBar::backgroundColourId,ReadableLookAndFeel::background());
        volumeSlider.setColour(juce::Slider::trackColourId,ReadableLookAndFeel::neon());
        volumeSlider.setColour(juce::Slider::thumbColourId,ReadableLookAndFeel::neon());
        volumeSlider.setColour(juce::Slider::textBoxTextColourId,ReadableLookAndFeel::white());
        volumeSlider.setColour(juce::Slider::textBoxBackgroundColourId,ReadableLookAndFeel::panel());
        volumeSlider.setColour(juce::Slider::textBoxOutlineColourId,ReadableLookAndFeel::neon());
        setButtonPalette(newProject); setButtonPalette(openProject); setButtonPalette(saveProject);
        setButtonPalette(saveAsProject); setButtonPalette(riffButton); setButtonPalette(effectsButton);
        setButtonPalette(pcKeyboardButton); setButtonPalette(openVideo); setButtonPalette(play);
        setButtonPalette(pause); setButtonPalette(stop); setButtonPalette(panicButton);
        setButtonPalette(addMarker); setButtonPalette(eraseMarker); setButtonPalette(autoMarkerButton);
        setButtonPalette(clearAllMarkersButton); setButtonPalette(undoMarkersButton);
        setButtonPalette(redoMarkersButton); setButtonPalette(refresh); setButtonPalette(outputButton);
        setButtonPalette(audioOutputButton); setButtonPalette(preloadClipButton);
        setButtonPalette(preloadAllButton); setButtonPalette(unloadAllButton);
        for(auto* box:{&appearanceBackground,&appearanceAccent,&pcOctaveChoice,&noteChoice,&clipDurationChoice,
                       &inputBox,&outputBox,&octaveChoice,&detectionSensitivity,&videoFadeDurationChoice,&audioFadeDurationChoice}) {
            box->setColour(juce::ComboBox::backgroundColourId,ReadableLookAndFeel::panel());
            box->setColour(juce::ComboBox::textColourId,ReadableLookAndFeel::white());
            box->setColour(juce::ComboBox::outlineColourId,ReadableLookAndFeel::neon().withAlpha(0.8f));
            box->setColour(juce::ComboBox::arrowColourId,ReadableLookAndFeel::neon());
        }
        videoStatus.setColour(juce::Label::textColourId,ReadableLookAndFeel::neon());
        preloadStatusLabel.setColour(juce::Label::textColourId,ReadableLookAndFeel::white());
        preloadProgressBar.setColour(juce::ProgressBar::backgroundColourId,ReadableLookAndFeel::panel());
        preloadProgressBar.setColour(juce::ProgressBar::foregroundColourId,ReadableLookAndFeel::neon());
        timeline.repaint();
        pinnedWaveform.repaint();
        repaint();
        for(auto* c:getChildren())c->repaint();
    }
    int pcKeySemitone(const juce::KeyPress& key) const {
        const auto ch=juce::CharacterFunctions::toLowerCase(key.getTextCharacter());
        const juce::String keys="qzsedftgyhuj";
        return keys.indexOfChar(ch);
    }
    void queuePcNote(int midiNote,bool on) {
        const int noteIndex=midiNote-24;
        if(noteIndex<0||noteIndex>=MaxNotes)return;
        const int track=juce::jlimit(0,3,state->selectedMidiVideoTrack.load());
        const int encoded=track*MaxNotes+noteIndex;
        std::function<void()> notify;
        {
            const juce::ScopedLock sl(state->lock);
            if(on) {
                if(noteIndex>=state->octaveCount*PitchCount)return;
                auto& markers=state->videoMarkers[(size_t)track][(size_t)noteIndex];
                state->lastPlayedNote=noteIndex;
                state->lastDetectedMidiNote.store(midiNote);
                state->lastDetectedMidiTrack.store(track);
                state->lastDetectedMidiIndex.store(noteIndex);
                state->lastDetectedMidiMs.store(juce::Time::getMillisecondCounter());
                if(markers.empty())return;
                double chosen=markers.front(),best=std::abs(chosen-state->playhead);
                for(double t:markers){const double d=std::abs(t-state->playhead);if(d<best){best=d;chosen=t;}}
                state->playhead=chosen;
                state->pendingTriggers.push_back(encoded);
                while(state->pendingTriggers.size()>128)state->pendingTriggers.pop_front();
            } else {
                state->pendingNoteOffs.push_back(encoded);
                while(state->pendingNoteOffs.size()>128)state->pendingNoteOffs.pop_front();
            }
            notify=state->dispatchPlayback;
        }
        if(notify)notify();
    }
    bool keyPressed(const juce::KeyPress& key,juce::Component*) override {
        if(key.getKeyCode()==juce::KeyPress::deleteKey && markerEditorWindow && markerEditorWindow->isVisible()) {
            if(dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent())!=nullptr)return false;
            return deleteLastPlayedNoteMarker();
        }
        if(!pcKeyboardButton.getToggleState())return false;
        if(dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent())!=nullptr)return false;
        const int semitone=pcKeySemitone(key);
        if(semitone<0||semitone>=12)return false;
        const int octave=juce::jlimit(0,5,pcOctaveChoice.getSelectedId()-1);
        const int midiNote=24+octave*12+semitone;
        const int keyCode=key.getKeyCode();
        if(pcHeldKeys.find(keyCode)==pcHeldKeys.end()) {
            pcHeldKeys[keyCode]=midiNote;
            queuePcNote(midiNote,true);
        }
        return true;
    }
    bool keyStateChanged(bool,juce::Component*) override {
        for(auto it=pcHeldKeys.begin();it!=pcHeldKeys.end();) {
            if(!juce::KeyPress::isKeyCurrentlyDown(it->first)) {
                queuePcNote(it->second,false);
                it=pcHeldKeys.erase(it);
            } else ++it;
        }
        return true;
    }
    void releasePcKeys() {
        for(const auto& item:pcHeldKeys)queuePcNote(item.second,false);
        pcHeldKeys.clear();
    }
    void changeOctaveCount(int count) {
        count=juce::jlimit(1,MaxOctaves,count);
        { const juce::ScopedLock sl(state->lock); state->octaveCount=count; }
        settings->setValue("octaveCount",count); settings->saveIfNeeded();
        rebuildNoteChoice();
        if(markerEditorWindow)refreshMarkerVideoChoices();
        timeline.refreshHeight(); timelineViewport.setViewPosition(0,0);
        markProjectDirty(); updatePreloadSelectionText();
    }
    void openMarkerEditor() {
        if(!markerEditorWindow) {
            refreshMarkerVideoChoices();
            removeChildComponent(videoView.get());videoView->setMarkerEditorMode(true);auto* content=new MarkerEditorContent(state,readableLookAndFeel,markerVideoButtons,*videoView,
                markerPreviewPlay,markerPreviewPause,markerPreviewStop,timelineViewport,pinnedWaveform,
                addMarker,eraseMarker,autoMarkerButton,detectionMode,detectionSensitivity,noteChoice,
                octaveChoice,clipDurationChoice,preloadClipButton,preloadAllButton,unloadAllButton,
                clearAllMarkersButton,undoMarkersButton,redoMarkersButton,compactMarkersButton,
                preloadProgressBar,videoStatus);
            markerEditorContent=content;
            content->addKeyListener(this);
            markerEditorWindow=std::make_unique<MarkerEditorWindow>(ReadableLookAndFeel::background(),[this]{
                if(videoView){
                    if(auto* parent=videoView->getParentComponent())parent->removeChildComponent(videoView.get());
                    videoView->setMarkerEditorMode(false);
                    addAndMakeVisible(*videoView);
                    resized();
                }
            });
            markerEditorWindow->setUsingNativeTitleBar(true);
            markerEditorWindow->setContentOwned(content,true);
            markerEditorWindow->setResizable(true,true);
            markerEditorWindow->setResizeLimits(1050,760,10000,10000);
            markerEditorWindow->centreWithSize(1500,1050);
        }
        if(markerEditorContent && videoView->getParentComponent()!=markerEditorContent){
            if(auto* parent=videoView->getParentComponent())parent->removeChildComponent(videoView.get());
            markerEditorContent->addAndMakeVisible(*videoView);
            markerEditorContent->resized();
        }
        videoView->setMarkerEditorMode(true);
        markerEditorWindow->setVisible(true);
        markerEditorWindow->toFront(true);
    }
    void refreshMarkerVideoChoices() {
        markerVideoFiles.clear();
        const auto primary=state->file;
        if(primary.existsAsFile()) markerVideoFiles.add(primary);
        if(videoView) {
            auto paths=videoView->getAdditionalVideoTrackPaths();
            for(const auto& path:paths) {
                juce::File file(path);
                if(file.existsAsFile() && !markerVideoFiles.contains(file)) markerVideoFiles.add(file);
            }
        }
        midiVideoChoice.clear(juce::dontSendNotification);
        for(int i=0;i<4;++i) {
            auto& button=markerVideoButtons[(size_t)i];
            const bool available=i<markerVideoFiles.size();
            button.setVisible(available);button.setEnabled(available);
            button.setButtonText(available?("VIDÉO "+juce::String(i+1)+" | "+markerVideoFiles[i].getFileName()):"VIDÉO "+juce::String(i+1)+" | Indisponible");
            button.setToggleState(available && markerVideoFiles[i].getFullPathName()==activeMarkerVideoPath,juce::dontSendNotification);
            const auto zoneColour=videoZoneColour(state->videoZoneColour[(size_t)i].load());button.setColour(juce::TextButton::buttonColourId,zoneColour.withAlpha(.18f));button.setColour(juce::TextButton::textColourOffId,zoneColour.brighter(.25f));button.setColour(juce::TextButton::textColourOnId,zoneColour);
            if(available)midiVideoChoice.addItem("Vidéo "+juce::String(i+1),i+1);
        }
        {const juce::ScopedLock sl(state->lock);for(int i=0;i<markerVideoFiles.size()&&i<4;++i){auto found=markersByVideo.find(markerVideoFiles[i].getFullPathName());if(found!=markersByVideo.end())state->videoMarkers[(size_t)i]=found->second;else if(i==0)state->videoMarkers[0]=state->markers;}}
        if(!markerVideoFiles.isEmpty()) {
            // Keep the live selection as the single source of truth. Refreshing
            // the editor must never restore an older value from preferences.
            int selected=markerVideoFiles.indexOf(juce::File(activeMarkerVideoPath));
            if(selected<0) selected=state->selectedMidiVideoTrack.load();
            selected=juce::jlimit(0,markerVideoFiles.size()-1,selected);
            state->selectedMidiVideoTrack.store(selected);
            midiVideoChoice.setSelectedId(selected+1,juce::dontSendNotification);
            videoView->setSelectedVideoTrack(selected);
            midiVideoChoice.setColour(juce::ComboBox::backgroundColourId,videoZoneColour(state->videoZoneColour[(size_t)selected].load()).darker(.72f));
            midiVideoChoice.setColour(juce::ComboBox::textColourId,videoZoneColour(state->videoZoneColour[(size_t)selected].load()).brighter(.35f));
            for(int i=0;i<4;++i)
                markerVideoButtons[(size_t)i].setToggleState(i==selected,juce::dontSendNotification);
            if(markerVideoFiles[selected].getFullPathName()!=activeMarkerVideoPath)
                switchMarkerFile(markerVideoFiles[selected]);
        }
    }
    void switchMarkerFile(const juce::File& selected) {
        if(!selected.existsAsFile())return;
        if(!markerVideoFiles.contains(selected))markerVideoFiles.add(selected);
        if(activeMarkerVideoPath.isNotEmpty()){auto previous=snapshotMarkers();markersByVideo[activeMarkerVideoPath]=previous;const int oldIndex=markerVideoFiles.indexOf(juce::File(activeMarkerVideoPath));if(oldIndex>=0&&oldIndex<4){const juce::ScopedLock sl(state->lock);state->videoMarkers[(size_t)oldIndex]=previous;}}
        MarkerSnapshot next{};
        auto found=markersByVideo.find(selected.getFullPathName());
        const int nextIndex=markerVideoFiles.indexOf(selected);
        if(found!=markersByVideo.end())next=found->second;else if(nextIndex>=0&&nextIndex<4){const juce::ScopedLock sl(state->lock);next=state->videoMarkers[(size_t)nextIndex];}
        {const juce::ScopedLock sl(state->lock);if(nextIndex>=0&&nextIndex<4)state->videoMarkers[(size_t)nextIndex]=next;state->markers=next;state->playhead=0.0;state->duration=0.0;state->lastPlayedNote=(state->lastDetectedMidiTrack.load()==nextIndex?state->lastDetectedMidiIndex.load():-1);}
        activeMarkerVideoPath=selected.getFullPathName();activeMarkerVideoFile=selected;
        const int selectedIndex=markerVideoFiles.indexOf(selected);videoView->setSelectedVideoTrack(juce::jmax(0,selectedIndex));midiVideoChoice.setSelectedId(juce::jmax(1,selectedIndex+1),juce::dontSendNotification);settings->setValue("midiVideoTrack",juce::jmax(1,selectedIndex+1));settings->saveIfNeeded();
        resetMarkerHistory();
        timeline.setDuration(60.0);timeline.setWaveform({});timeline.repaint();
        startWaveformAnalysis(false);
        for(int i=0;i<4;++i)markerVideoButtons[(size_t)i].setToggleState(i<markerVideoFiles.size() && markerVideoFiles[i]==selected,juce::dontSendNotification);
        videoStatus.setText("Vidéo sélectionnée dans l'éditeur : "+selected.getFileName(),juce::dontSendNotification);
    }
    void selectMarkerVideo(int index) {
        if(index<0 || index>=markerVideoFiles.size())return;
        videoView->setSelectedVideoTrack(index);
        const juce::File selected=markerVideoFiles[index];
        if(selected.existsAsFile() && selected.getFullPathName()!=activeMarkerVideoPath)switchMarkerFile(selected);
        midiVideoChoice.setSelectedId(index+1,juce::dontSendNotification);rebuildNoteChoice();midiVideoChoice.setColour(juce::ComboBox::backgroundColourId,videoZoneColour(state->videoZoneColour[(size_t)index].load()).darker(.72f));midiVideoChoice.setColour(juce::ComboBox::textColourId,videoZoneColour(state->videoZoneColour[(size_t)index].load()).brighter(.35f));settings->setValue("midiVideoTrack",index+1);settings->saveIfNeeded();
    }
    bool deleteLastPlayedNoteMarker() {
        int note=-1;
        {
            const juce::ScopedLock sl(state->lock);
            note=state->lastPlayedNote;
            if(note<0 || note>=MaxNotes)return false;
            state->markers[(size_t)note].clear();
            state->lastPlayedNote=-1;
        }
        saveMarkers(note);
        timeline.repaint();
        rebuildNoteChoice();
        videoStatus.setText("Marqueurs effacés pour la dernière note jouée (Do1 + "+juce::String(note)+" demi-tons).",juce::dontSendNotification);
        return true;
    }
    void compactMarkerNotes() {
        MarkerSnapshot compacted{};
        {
            const juce::ScopedLock sl(state->lock);
            int destination=0;
            for(int source=0;source<MaxNotes && destination<MaxNotes;++source)
                if(!state->markers[(size_t)source].empty())compacted[(size_t)destination++]=state->markers[(size_t)source];
            state->markers=compacted;
        }
        saveMarkers();timeline.repaint();rebuildNoteChoice();
        videoStatus.setText(juce::String::fromUTF8(u8"Marqueurs regroup\u00e9s sur les notes cons\u00e9cutives, de Do vers le haut. Les positions dans la vid\u00e9o sont conserv\u00e9es."),juce::dontSendNotification);
    }
    void openLooperWindow(){if(!looperWindow)looperWindow=std::make_unique<LooperWindow>(state);looperWindow->setVisible(true);looperWindow->toFront(true);}
    void openRiffEditor(int trackIndex) {
        const int index=juce::jlimit(0,3,trackIndex);
        if(!riffWindows[(size_t)index]) riffWindows[(size_t)index]=std::make_unique<RiffSequencerWindow>(state,index,[this]{markProjectDirty();});
        riffWindows[(size_t)index]->syncControls();riffWindows[(size_t)index]->setVisible(true);riffWindows[(size_t)index]->toFront(true);
    }
    void rebuildNoteChoice() {
        const int previous=noteChoice.getSelectedId();
        int count=1; { const juce::ScopedLock sl(state->lock); count=state->octaveCount; }
        noteChoice.clear(juce::dontSendNotification);
        const int selectedTrack=juce::jlimit(0,3,state->selectedMidiVideoTrack.load());
        for(int i=0;i<count*PitchCount;++i) noteChoice.addItem(noteLabel(i),i+1);
        noteChoice.setSelectedId(juce::jlimit(1,count*PitchCount,previous>0?previous:1),juce::dontSendNotification);
    }
    void resized() override {
        auto a=getLocalBounds().reduced(22);a.removeFromTop(72);
        auto projectBar=a.removeFromTop(38);
        fileMenuButton.setBounds(projectBar.removeFromLeft(112));projectBar.removeFromLeft(8);
        effectsMenuButton.setBounds(projectBar.removeFromLeft(112));projectBar.removeFromLeft(8);
        settingsMenuButton.setBounds(projectBar.removeFromLeft(145));projectBar.removeFromLeft(8);markerEditorButton.setBounds(projectBar.removeFromLeft(175));projectBar.removeFromLeft(8);midiVideoChoice.setBounds(projectBar.removeFromLeft(160));projectBar.removeFromLeft(8);
        volumeLabel.setBounds(projectBar.removeFromLeft(58));volumeSlider.setBounds(projectBar.removeFromLeft(210));
        a.removeFromTop(8);
        auto top=a.removeFromTop(390);
        auto fxArea=top.removeFromRight(760).reduced(8);
        auto previewArea=top.removeFromLeft(570).reduced(4);
        const int previewHeight=juce::jmin(300,previewArea.getHeight()-66);
        if(videoView->getParentComponent()==this)videoView->setBounds(previewArea.removeFromTop(previewHeight));else previewArea.removeFromTop(previewHeight);
        auto videoSettings=previewArea.removeFromTop(62);
        auto videoSettingsTop=videoSettings.removeFromTop(29);
        videoSettingsTop.removeFromLeft(160);
        localMuteButton.setBounds(videoSettingsTop.removeFromLeft(115).reduced(2,0));
        auto videoSettingsBottom=videoSettings.removeFromTop(29);
        videoReleaseButton.setBounds(videoSettingsBottom.removeFromLeft(115).reduced(2,0));
        videoFadeDurationChoice.setBounds(videoSettingsBottom.removeFromLeft(70).reduced(2,0));
        audioReleaseButton.setBounds(videoSettingsBottom.removeFromLeft(115).reduced(2,0));
        audioFadeDurationChoice.setBounds(videoSettingsBottom.removeFromLeft(70).reduced(2,0));
        videoModeButton.setBounds(previewArea.removeFromTop(30).withWidth(190));
        auto controls=top.reduced(10,0);
        openVideo.setBounds(controls.removeFromTop(34));controls.removeFromTop(5);
        addVideoTrackButton.setBounds(controls.removeFromTop(32));controls.removeFromTop(5);
        auto transport=controls.removeFromTop(32);
        const int transportWidth=transport.getWidth()/4;
        play.setBounds(transport.removeFromLeft(transportWidth).reduced(2,0));
        pause.setBounds(transport.removeFromLeft(transportWidth).reduced(2,0));
        stop.setBounds(transport.removeFromLeft(transportWidth).reduced(2,0));
        panicButton.setBounds(transport.reduced(2,0));
        controls.removeFromTop(5);
        inputLabel.setBounds(controls.removeFromTop(20));inputBox.setBounds(controls.removeFromTop(28));controls.removeFromTop(5);
        outputLabel.setBounds(controls.removeFromTop(20));outputBox.setBounds(controls.removeFromTop(28));refresh.setBounds(controls.removeFromTop(30));audioOutputButton.setBounds(controls.removeFromTop(44));
        fxArea.removeFromBottom(38);
        for(int i=0;i<EffectCount;++i) {
            const int col=i%3, row=i/3;
            auto cell=fxArea.withX(fxArea.getX()+col*(fxArea.getWidth()/3))
                            .withY(fxArea.getY()+row*(fxArea.getHeight()/4))
                            .withWidth(fxArea.getWidth()/3-6).withHeight(fxArea.getHeight()/4-3);
            effectNameLabels[(size_t)i].setBounds(cell.removeFromTop(18));
            effectLearnButtons[(size_t)i].setBounds(cell.removeFromTop(22));
        }
        a.removeFromTop(8);auto timelineHead=a.removeFromTop(32);
        addMarker.setBounds(0,0,0,0);
        
        
        
        
        a.removeFromTop(5);auto noteRow=a.removeFromTop(32);
        
        
        
        a.removeFromTop(5);auto preloadButtons=a.removeFromTop(32);
        
        
        
        a.removeFromTop(5);auto markerTools=a.removeFromTop(28);
        
        
        
        a.removeFromTop(5);auto preloadRow=a.removeFromTop(24);
        
        a.removeFromTop(5);a.removeFromTop(4);arrangementTimeline.setBounds(a.removeFromTop(220));a.removeFromTop(8);
        outputButton.setBounds(a.removeFromTop(38).withWidth(250));
    }
private:
    using MarkerSnapshot = std::array<std::vector<double>,MaxNotes>;
    std::map<juce::String,MarkerSnapshot> markersByVideo;
    juce::String activeMarkerVideoPath;
    MarkerSnapshot markerHistoryCurrent{};
    std::deque<MarkerSnapshot> markerUndoHistory, markerRedoHistory;
    bool markerHistoryInitialized=false;
    double lastTimelineDuration=0.0;
    bool timelineDurationNeedsUpdate(double duration) const { return std::abs(duration - lastTimelineDuration) > 0.02; }
    void markProjectDirty(){projectDirty=true;nextAutoSaveMs=juce::Time::getMillisecondCounter()+1000;}
    MarkerSnapshot snapshotMarkers() const {
        MarkerSnapshot snapshot;
        const juce::ScopedLock sl(state->lock);
        snapshot=state->markers;
        return snapshot;
    }
    void resetMarkerHistory() {
        markerHistoryCurrent=snapshotMarkers();
        markerUndoHistory.clear();
        markerRedoHistory.clear();
        markerHistoryInitialized=true;
    }
    void persistMarkerSnapshot(const MarkerSnapshot& snapshot) {
        if(activeMarkerVideoPath.isNotEmpty()) markersByVideo[activeMarkerVideoPath]=snapshot;
        {
            const juce::ScopedLock sl(state->lock);
            state->markers=snapshot;
            const int activeIndex=markerVideoFiles.indexOf(juce::File(activeMarkerVideoPath));if(activeIndex>=0&&activeIndex<4)state->videoMarkers[(size_t)activeIndex]=snapshot;
            for(int i=0;i<MaxNotes;++i)
                settings->setValue("markers"+juce::String(i),markerString(state->markers[(size_t)i]));
        }
        settings->saveIfNeeded();
        markProjectDirty();
        if(outputWindow) outputWindow->clearPreparedClips();
        timeline.repaint();
    }
    void clearAllDetectedMarkers() {
        const auto before=snapshotMarkers();
        bool any=false;
        for(const auto& note:before) if(!note.empty()){any=true;break;}
        if(!any){videoStatus.setText(juce::String::fromUTF8(u8"Aucune d\u00e9tection \u00e0 effacer."),juce::dontSendNotification);return;}
        {
            const juce::ScopedLock sl(state->lock);
            for(auto& note:state->markers) note.clear();
        }
        saveMarkers();
        videoStatus.setText(juce::String::fromUTF8(u8"Toutes les d\u00e9tections ont \u00e9t\u00e9 effac\u00e9es. Utilise Annuler pour les restaurer."),juce::dontSendNotification);
    }
    void undoMarkerChange() {
        if(markerUndoHistory.empty()){videoStatus.setText(juce::String::fromUTF8(u8"Rien \u00e0 annuler."),juce::dontSendNotification);return;}
        markerRedoHistory.push_back(snapshotMarkers());
        auto previous=markerUndoHistory.back();
        markerUndoHistory.pop_back();
        markerHistoryCurrent=previous;
        persistMarkerSnapshot(previous);
        videoStatus.setText(juce::String::fromUTF8(u8"Derni\u00e8re modification des rep\u00e8res annul\u00e9e."),juce::dontSendNotification);
    }
    void redoMarkerChange() {
        if(markerRedoHistory.empty()){videoStatus.setText(juce::String::fromUTF8(u8"Rien \u00e0 r\u00e9tablir."),juce::dontSendNotification);return;}
        markerUndoHistory.push_back(snapshotMarkers());
        auto next=markerRedoHistory.back();
        markerRedoHistory.pop_back();
        markerHistoryCurrent=next;
        persistMarkerSnapshot(next);
        videoStatus.setText(juce::String::fromUTF8(u8"Modification des rep\u00e8res r\u00e9tablie."),juce::dontSendNotification);
    }
    void timerCallback() override {
        const juce::uint32 detectedMs=state->lastDetectedMidiMs.load();
        if(detectedMs!=0 && detectedMs!=lastHandledDetectedMidiMs){
            lastHandledDetectedMidiMs=detectedMs;
            const int detectedTrack=state->lastDetectedMidiTrack.load();
            const int detectedIndex=state->lastDetectedMidiIndex.load();
            if(detectedTrack>=0 && detectedTrack<markerVideoFiles.size() && detectedIndex>=0 && detectedIndex<MaxNotes){
                const int neededOctaves=juce::jlimit(1,MaxOctaves,(detectedIndex/PitchCount)+1);
                if(neededOctaves>state->octaveCount)changeOctaveCount(neededOctaves);
                selectMarkerVideo(detectedTrack);
                noteChoice.setSelectedId(detectedIndex+1,juce::dontSendNotification);
                timeline.repaint();
            }
        }
        bool midiLoopDispatch=false;std::function<void()> midiLoopNotify;
        {
            const juce::ScopedLock sl(state->lock);const int duration=state->looperMidiDurationMs.load();
            if(state->looperMidiPlaying.load()&&duration>0){
                const int elapsed=(int)(juce::Time::getMillisecondCounter()-state->looperMidiStartMs.load())%duration;
                const int previous=state->looperMidiLastElapsedMs.load();if(previous>=0&&elapsed<previous)state->looperMidiPlaybackIndex=0;
                while(state->looperMidiPlaybackIndex<state->looperMidiEvents.size()&&state->looperMidiEvents[state->looperMidiPlaybackIndex].timeMs<=elapsed){const auto event=state->looperMidiEvents[state->looperMidiPlaybackIndex++];if(event.noteOn)state->pendingTriggers.push_back(event.note);else state->pendingNoteOffs.push_back(event.note);midiLoopDispatch=true;}
                state->looperMidiLastElapsedMs.store(elapsed);if(midiLoopDispatch)midiLoopNotify=state->dispatchPlayback;
            }
        }
        if(midiLoopNotify)midiLoopNotify();
        if(activeMarkerVideoFile.existsAsFile()){
            double p=videoView->selectedVideoPosition();
            double duration=videoView->selectedVideoDuration();
            {
                const juce::ScopedLock sl(state->lock);
                if(videoView->selectedVideoIsPlaying())
                    state->playhead=p;
                if(duration>0.0)
                    state->duration=duration;
            }
            if(duration>0.0 && timelineDurationNeedsUpdate(duration)){lastTimelineDuration=duration;timeline.setDuration(duration);}
            timeline.repaint();
        }
        // The pinned waveform is static between analysis jobs; repaint it only when its data changes.
        bool effectMappingChanged=false;
        {
            const juce::ScopedLock sl(state->lock);
            for(int i=0;i<EffectCount;++i) {
                const auto key="effectCC"+juce::String(SavedEffectIds[(size_t)i]);
                const int cc=state->effectCC[(size_t)i];
                if(settings->getIntValue(key,-1)!=cc) {
                    settings->setValue(key,cc);
                    effectMappingChanged=true;
                }
            }
        }
        if(effectMappingChanged) settings->saveIfNeeded();
        updateEffectControlText();
        { const int rcc=state->reverbCC.load(), scc=state->stutterCC.load();
          bool changed=settings->getIntValue("reverbCC",-1)!=rcc || settings->getIntValue("stutterCC",-1)!=scc;
          if(settings->getIntValue("reverbCC",-1)!=rcc) settings->setValue("reverbCC",rcc);
          if(settings->getIntValue("stutterCC",-1)!=scc) settings->setValue("stutterCC",scc);
          const float ra=state->reverbAmount.load(), sa=state->stutterAmount.load();
          if(std::abs(settings->getDoubleValue("reverbAmount",0.0)-(double)ra)>0.005) {settings->setValue("reverbAmount",(double)ra);changed=true;}
          if(std::abs(settings->getDoubleValue("stutterAmount",0.0)-(double)sa)>0.005) {settings->setValue("stutterAmount",(double)sa);changed=true;}
          if(changed) settings->saveIfNeeded();
          if(!reverbAmountSlider.isMouseButtonDown() && std::abs(reverbAmountSlider.getValue()-ra)>0.015) reverbAmountSlider.setValue(ra,juce::dontSendNotification);
          if(!stutterAmountSlider.isMouseButtonDown() && std::abs(stutterAmountSlider.getValue()-sa)>0.015) stutterAmountSlider.setValue(sa,juce::dontSendNotification);
          reverbLearn.setButtonText(state->learnAudioEffect==0?"Tourne un pot...":"CC "+(rcc<0?juce::String("--"):juce::String(rcc)));
          stutterLearn.setButtonText(state->learnAudioEffect==1?"Tourne un pot...":"CC "+(scc<0?juce::String("--"):juce::String(scc)));
        }
        if(preloadFeedback){
            double progress = 0.0;
            bool running = false;
            juce::String message;
            {
                const juce::ScopedLock sl(preloadFeedback->lock);
                progress = preloadFeedback->progress;
                running = preloadFeedback->running;
                message = preloadFeedback->message;
            }
            preloadProgressValue = progress;
            if(message != lastPreloadMessage){
                lastPreloadMessage = message;
                preloadStatusLabel.setText(message,juce::dontSendNotification);
            }
            preloadClipButton.setEnabled(!running && !batchPreloadActive);preloadAllButton.setEnabled(!running);
        }
        if(projectDirty && juce::Time::getMillisecondCounter() >= nextAutoSaveMs){
            writeRecoveryProject();projectDirty=false;nextAutoSaveMs=juce::Time::getMillisecondCounter()+3000;
        }
    }
    void chooseVideo(){chooser=std::make_unique<juce::FileChooser>(juce::String::fromUTF8(u8"Choisir une vid\u00e9o"),juce::File(),"*.mp4;*.mov;*.m4v;*.avi;*.wmv");chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[this](const juce::FileChooser& c){auto f=c.getResult();if(f.existsAsFile())loadVideo(f);chooser.reset();});}
    void startWaveformAnalysis(bool assignMarkers)
    {
        juce::File source=activeMarkerVideoFile;
        if(!source.existsAsFile()){const juce::ScopedLock sl(state->lock);source=state->file;}
        if(!source.existsAsFile()){videoStatus.setText(juce::String::fromUTF8(u8"Charge une vid\u00e9o avant l'analyse audio."),juce::dontSendNotification);return;}
        const int generation=++waveformGeneration;
        const int sensitivity=juce::jlimit(1,10,detectionSensitivity.getSelectedId());
        const int mode=juce::jlimit(1,3,detectionMode.getSelectedId());        const auto analysisRange=timeline.getAnalysisRange();
        if(assignMarkers){autoMarkerButton.setEnabled(false);videoStatus.setText("Analyse des attaques audio en cours...",juce::dontSendNotification);}
        juce::Component::SafePointer<MainView> safe(this);
        waveformJobs.addJob(new WaveformJob(source,sensitivity,mode,analysisRange.first,analysisRange.second,
            [safe,source,generation,assignMarkers](std::vector<float> peaks,std::vector<double> starts,juce::File audio)mutable{
                if(!safe||safe->waveformGeneration!=generation)return;
                bool current=(safe->activeMarkerVideoFile==source);
                if(!current)return;
                safe->setWaveformData(std::move(peaks));safe->detectedOnsets=starts;
                if(audio.existsAsFile()){safe->ensureOutputWindow();if(safe->outputWindow)safe->outputWindow->setTimelineAudioFile(audio);}
                safe->autoMarkerButton.setEnabled(true);
                if(assignMarkers)safe->applyDetectedMarkers();
                else safe->videoStatus.setText(juce::String::fromUTF8(u8"Forme d'onde pr\u00eate. ")+juce::String(starts.size())+juce::String::fromUTF8(u8" attaques potentielles d\u00e9tect\u00e9es."),juce::dontSendNotification);
            }),true);
    }

    void applyDetectedMarkers()
    {
        if(detectedOnsets.empty()){videoStatus.setText(juce::String::fromUTF8(u8"Aucune attaque nette dans la zone s\u00e9lectionn\u00e9e. Essaie une autre sensibilit\u00e9 ou une autre portion."),juce::dontSendNotification);return;}
        int assigned=0, firstAssigned=-1, lastAssigned=-1, activeNotes=1, duplicatesSkipped=0;
        {
            const juce::ScopedLock sl(state->lock);
            activeNotes=juce::jmin((int)state->markers.size(),state->octaveCount*PitchCount);
            int nextFree=0;
            for(double onset:detectedOnsets)
            {
                bool alreadyAssigned=false;
                for(int note=0;note<activeNotes && !alreadyAssigned;++note)
                    for(double existing:state->markers[(size_t)note])
                        if(std::abs(existing-onset)<0.06){alreadyAssigned=true;break;}
                if(alreadyAssigned){++duplicatesSkipped;continue;}
                while(nextFree<activeNotes&&!state->markers[(size_t)nextFree].empty())++nextFree;
                if(nextFree>=activeNotes)break;
                state->markers[(size_t)nextFree].push_back(onset);
                if(firstAssigned<0)firstAssigned=nextFree;
                lastAssigned=nextFree;
                ++assigned;
                ++nextFree;
            }
        }
        if(assigned==0){videoStatus.setText(juce::String::fromUTF8(u8"Toutes les notes disponibles ont d\u00e9j\u00e0 un marqueur. Augmente le nombre d\u2019octaves ou efface les marqueurs pour recommencer."),juce::dontSendNotification);return;}
        saveMarkers();timeline.repaint();
        const auto range=timeline.getAnalysisRange();
        videoStatus.setText(juce::String::fromUTF8(u8"Portion analys\u00e9e : ")+juce::String(range.first,2)+juce::String::fromUTF8(u8" \u00e0 ")+juce::String(range.second,2)+" s. "
            +juce::String(assigned)+juce::String::fromUTF8(u8" notes ajout\u00e9es de ")+noteLabel(firstAssigned)+juce::String::fromUTF8(u8" \u00e0 ")+noteLabel(lastAssigned)
            +(detectedOnsets.size()>(size_t)(assigned+duplicatesSkipped)?" ("+juce::String((int)detectedOnsets.size()-assigned-duplicatesSkipped)+juce::String::fromUTF8(u8" attaques non attribu\u00e9es, faute de notes libres)."):".")
            +(duplicatesSkipped>0?" "+juce::String(duplicatesSkipped)+juce::String::fromUTF8(u8" attaque(s) d\u00e9j\u00e0 attribu\u00e9e(s) ignor\u00e9e(s)."):""),
            juce::dontSendNotification);
        setPreloadMessage(juce::String::fromUTF8(u8"D\u00e9tection ajout\u00e9e sans effacer les portions pr\u00e9c\u00e9dentes. Pr\u00e9charge les notes n\u00e9cessaires."));
    }
    void loadVideo(const juce::File& f){
        if(f.existsAsFile()){
            {const juce::ScopedLock sl(state->lock);state->file=f;state->duration=0.0;state->playhead=0.0;state->pendingTriggers.clear();}
            activeMarkerVideoPath=f.getFullPathName();activeMarkerVideoFile=f;
            videoView->setSelectedVideoTrack(0);
            timeline.setDuration(60.0);timeline.setWaveform({});timeline.repaint();
            startWaveformAnalysis(false);
            videoStatus.setText("Vidéo source chargée dans l'éditeur : "+f.getFileName(),juce::dontSendNotification);
            settings->setValue("video",f.getFullPathName());settings->saveIfNeeded();
            cancelPreload(juce::String::fromUTF8(u8"Vid\u00e9o charg\u00e9e. Place un marqueur puis clique sur Pr\u00e9charger."));
            if(outputWindow)outputWindow->clearPreparedClips();
            refreshMarkerVideoChoices();
        }else videoStatus.setText(juce::String::fromUTF8(u8"Fichier vid\u00e9o introuvable : ")+f.getFullPathName(),juce::dontSendNotification);
    }
    void setPreloadMessage(const juce::String& message, double progress = 0.0, bool running = false)
    {
        if (!preloadFeedback)
            preloadFeedback = std::make_shared<ClipPreloadFeedback>();
        const juce::ScopedLock sl(preloadFeedback->lock);
        preloadFeedback->message = message;
        preloadFeedback->progress = juce::jlimit(0.0, 1.0, progress);
        preloadFeedback->running = running;
    }

    bool preloadIsRunning() const
    {
        if (!preloadFeedback)
            return false;
        const juce::ScopedLock sl(preloadFeedback->lock);
        return preloadFeedback->running;
    }

    void cancelPreload(const juce::String& reason)
    {
        batchPreloadActive=false;
        batchPreloadNotes.clear();
        batchPreloadPosition=0;
        preloadAllButton.setEnabled(true);
        ++preloadGeneration;
        clipJobs.removeAllJobs(true, 0);
        preloadNoteIndex = -1;
        // A cancelled worker keeps its own feedback object and cannot overwrite
        // progress for a later preload operation.
        preloadFeedback = std::make_shared<ClipPreloadFeedback>();
        setPreloadMessage(reason);
        lastPreloadMessage = {};
        preloadProgressValue = 0.0;
        preloadClipButton.setEnabled(true);
        preloadStatusLabel.setText(reason,juce::dontSendNotification);
    }

    void updatePreloadSelectionText()
    {
        const int note = noteChoice.getSelectedId() - 1;
        if (note < 0 || note >= state->octaveCount*PitchCount || preloadIsRunning())
            return;
        double marker = -1.0;
        {
            const juce::ScopedLock sl(state->lock);
            if (!state->markers[(size_t) note].empty())
                marker = state->markers[(size_t) note].front();
        }
        if (marker < 0.0)
            setPreloadMessage("Note " + noteLabel(note)
                              + juce::String::fromUTF8(u8" : aucun marqueur. Place-le avant de pr\u00e9charger."));
        else
            setPreloadMessage("Note " + noteLabel(note)
                              + juce::String::fromUTF8(u8" : rep\u00e8re \u00e0 ") + juce::String(marker, 3)
                              + juce::String::fromUTF8(u8" s. Pr\u00e9chargement manuel disponible."));
        lastPreloadMessage = {};
    }

    void startSelectedClipPreload(bool batchRun)
    {
        const int note = noteChoice.getSelectedId() - 1;
        const int track = markerVideoFiles.indexOf(activeMarkerVideoFile);
        if (note < 0 || note >= state->octaveCount*PitchCount || track < 0 || track >= markerVideoFiles.size())
            return;

        juce::File source=activeMarkerVideoFile;
        double markerStart = -1.0;
        {
            const juce::ScopedLock sl(state->lock);
            if(!source.existsAsFile())source = state->file;
            if (!state->markers[(size_t) note].empty())
                markerStart = state->markers[(size_t) note].front();
        }

        if (!source.existsAsFile())
        {
            if(batchRun){batchPreloadActive=false;batchPreloadNotes.clear();preloadAllButton.setEnabled(true);}
            setPreloadMessage(juce::String::fromUTF8(u8"Charge d'abord une vid\u00e9o source."));
            lastPreloadMessage = {};
            return;
        }
        if (markerStart < 0.0)
        {
            setPreloadMessage(juce::String::fromUTF8(u8"Aucun rep\u00e8re pour ") + noteLabel(note)
                              + juce::String::fromUTF8(u8". Place le marqueur avant de pr\u00e9charger."));
            lastPreloadMessage = {};
            return;
        }

        ++preloadGeneration;
        const int generation = preloadGeneration;
        clipJobs.removeAllJobs(true, 0);
        preloadFeedback = std::make_shared<ClipPreloadFeedback>();
        preloadNoteIndex = note;
        setPreloadMessage(batchRun ? (juce::String::fromUTF8(u8"Pr\u00e9chargement global ") + juce::String(batchPreloadPosition)
                          + " / " + juce::String(batchPreloadNotes.size()) + " : " + noteLabel(note))
                          : (juce::String::fromUTF8(u8"Pr\u00e9paration de ") + noteLabel(note) + " depuis " + juce::String(markerStart, 3) + " s..."),
                          0.0, true);
        lastPreloadMessage = {};
        preloadProgressValue = 0.0;
        preloadClipButton.setEnabled(false);

        ensureOutputWindow();
        juce::Component::SafePointer<MainView> safe(this);
        auto feedback = preloadFeedback;
        clipJobs.addJob(new ClipPreloadJob(source, note, markerStart, clipDuration, feedback,
            [safe, generation, seconds = clipDuration, batchRun, track](int finishedNote,
                                                        PreparedClip clip,
                                                        juce::String message,
                                                        bool success) mutable
            {
                if (!safe || safe->preloadGeneration != generation)
                    return;

                safe->preloadNoteIndex = -1;
                if (success)
                    safe->outputWindow->setPreparedClip(track, finishedNote, std::move(clip), seconds);
                else
                    safe->outputWindow->clearPreparedClip(track, finishedNote);

                {
                    const juce::ScopedLock sl(safe->preloadFeedback->lock);
                    safe->preloadFeedback->running = false;
                    safe->preloadFeedback->progress = success ? 1.0 : 0.0;
                    safe->preloadFeedback->message = message;
                }
                safe->lastPreloadMessage = {};
                safe->preloadClipButton.setEnabled(true);
                safe->preloadProgressValue = success ? 1.0 : 0.0;
                if(batchRun && safe->batchPreloadActive) safe->startNextBatchPreload();
            }), true);
    }

    void startAllClipsPreload()
    {
        if(preloadIsRunning()) return;
        batchPreloadNotes.clear();
        {
            const juce::ScopedLock sl(state->lock);
            const int count=juce::jmin((int)state->markers.size(),state->octaveCount*PitchCount);
            for(int i=0;i<count;++i)
                if(!state->markers[(size_t)i].empty()) batchPreloadNotes.push_back(i);
        }
        if(batchPreloadNotes.empty()) { setPreloadMessage(juce::String::fromUTF8(u8"Aucune note ne poss\u00e8de de marqueur \u00e0 pr\u00e9charger.")); lastPreloadMessage={}; return; }
        batchPreloadActive=true;
        batchPreloadPosition=0;
        startNextBatchPreload();
    }

    void startNextBatchPreload()
    {
        if(!batchPreloadActive) return;
        if(batchPreloadPosition >= (int)batchPreloadNotes.size()) {
            batchPreloadActive=false;
            batchPreloadNotes.clear();
            preloadClipButton.setEnabled(true);
            preloadAllButton.setEnabled(true);
            setPreloadMessage(juce::String::fromUTF8(u8"Pr\u00e9chargement termin\u00e9 : toutes les notes avec marqueur sont pr\u00eates."),1.0,false);
            lastPreloadMessage={};
            return;
        }
        const int note=batchPreloadNotes[(size_t)batchPreloadPosition++];
        noteChoice.setSelectedId(note+1,juce::dontSendNotification);
        startSelectedClipPreload(true);
        setPreloadMessage(juce::String::fromUTF8(u8"Pr\u00e9chargement global : note ") + juce::String(batchPreloadPosition)
            + " / " + juce::String(batchPreloadNotes.size()) + " (" + noteLabel(note) + ")",0.0,true);
        lastPreloadMessage={};
    }

    void ensureOutputWindow(){if(!outputWindow){outputWindow=std::make_unique<OutputWindow>(*videoView);outputWindow->setPreviewDuration(clipDuration);outputWindow->setCloseCallback([this]{embedVideo();});}}
    void detachVideo(){ensureOutputWindow();removeChildComponent(videoView.get());outputWindow->attachVideo();outputWindow->setVisible(true);outputWindow->toFront(true);videoModeButton.setButtonText(juce::String::fromUTF8(u8"Int\u00e9grer la vid\u00e9o"));resized();}
    void embedVideo(){if(outputWindow){outputWindow->detachVideo();outputWindow->setVisible(false);}addAndMakeVisible(*videoView);videoModeButton.setButtonText(juce::String::fromUTF8(u8"D\u00e9tacher la vid\u00e9o"));resized();}
    void toggleVideoMode(){if(videoView->getParentComponent()==this)detachVideo();else embedVideo();}
    juce::File recoveryProjectFile() const {
        auto dir=juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("MIDI Video Player");
        dir.createDirectory();return dir.getChildFile("Recovery.mvproj");
    }
    juce::var makeProjectData(){
        auto* obj=new juce::DynamicObject();juce::var root(obj);
        const juce::ScopedLock sl(state->lock);
        obj->setProperty("formatVersion",4);
        obj->setProperty("video",state->file.getFullPathName());
        juce::Array<juce::var> extraVideoPaths;
        if(videoView)for(const auto& path:videoView->getAdditionalVideoTrackPaths())extraVideoPaths.add(path);
        obj->setProperty("additionalVideoTracks",extraVideoPaths);
        obj->setProperty("clipDuration", clipDuration);
        obj->setProperty("midiInput",settings->getValue("input"));
        obj->setProperty("midiOutput",settings->getValue("output"));
        juce::Array<juce::var> all;
        for(int i=0;i<MaxNotes;++i) all.add(markerString(state->markers[(size_t)i]));
        obj->setProperty("markers",all);
        auto savedMarkerSets=markersByVideo;
        if(activeMarkerVideoPath.isNotEmpty()) savedMarkerSets[activeMarkerVideoPath]=snapshotMarkers();
        juce::Array<juce::var> markerSetArray;
        for(const auto& entry:savedMarkerSets) {
            auto* markerSet=new juce::DynamicObject();
            markerSet->setProperty("path",entry.first);
            juce::Array<juce::var> markerValues;
            for(const auto& noteMarkers:entry.second) markerValues.add(markerString(noteMarkers));
            markerSet->setProperty("markers",markerValues);
            markerSetArray.add(juce::var(markerSet));
        }
        obj->setProperty("markerSets",markerSetArray);
        obj->setProperty("octaveCount",state->octaveCount);
        for(int track=0;track<4;++track) {
            juce::String riffPattern, riffLengths;
            for (const auto& cell : state->riffSteps[(size_t)track]) riffPattern += cell.load() != 0 ? "1" : "0";
            for (const auto& length : state->riffLengths[(size_t)track]) riffLengths += juce::String(length.load()) + ",";
            obj->setProperty("riffPattern"+juce::String(track+1),riffPattern);
            obj->setProperty("riffLengths"+juce::String(track+1),riffLengths);
            obj->setProperty("trackMuteCC"+juce::String(track+1),state->trackMuteCC[(size_t)track].load());
            obj->setProperty("videoZoneStart"+juce::String(track+1),state->videoZoneStart[(size_t)track].load());
            obj->setProperty("videoZoneEnd"+juce::String(track+1),state->videoZoneEnd[(size_t)track].load());
            obj->setProperty("videoZoneColour"+juce::String(track+1),state->videoZoneColour[(size_t)track].load());
        }
        // Keep legacy fields for projects opened by earlier versions.
        juce::String legacyPattern, legacyLengths;
        for(const auto& cell:state->riffSteps[0]) legacyPattern += cell.load()?"1":"0";
        for(const auto& length:state->riffLengths[0]) legacyLengths += juce::String(length.load())+",";
        obj->setProperty("riffPattern",legacyPattern);
        obj->setProperty("riffLengths",legacyLengths);
        juce::Array<juce::var> arrangement;
        for(int track=0;track<4;++track) {
            juce::String row;
            for(int bar=0;bar<16;++bar) row += state->arrangementBlocks[(size_t)track][(size_t)bar].load() ? "1" : "0";
            arrangement.add(row);
            obj->setProperty("trackMuted"+juce::String(track+1),state->trackMuted[(size_t)track].load());
        }
        obj->setProperty("arrangementBlocks",arrangement);
        obj->setProperty("loopEnabled",state->arrangementLoopEnabled.load());
        obj->setProperty("loopStart",state->arrangementLoopStart.load());
        obj->setProperty("loopEnd",state->arrangementLoopEnd.load());
        obj->setProperty("riffNoteLength",state->riffNoteLength.load());
        obj->setProperty("riffBpm",state->riffBpm.load());
        return root;
    }
    bool writeProjectFile(const juce::File& file){
        auto json=juce::JSON::toString(makeProjectData(),true);
        if(!file.replaceWithText(json)) return false;
        if(file!=recoveryProjectFile()){
            settings->setValue("lastProject",file.getFullPathName());settings->saveIfNeeded();
            recoveryProjectFile().deleteFile();currentProject=file;
        }
        projectDirty=false;return true;
    }
    void writeRecoveryProject(){auto f=recoveryProjectFile();f.replaceWithText(juce::JSON::toString(makeProjectData(),true));}
    void saveProjectAction(){
        if(currentProject.existsAsFile()){
            if(writeProjectFile(currentProject)) videoStatus.setText(juce::String::fromUTF8(u8"Projet enregistr\u00e9 : ")+currentProject.getFileName(),juce::dontSendNotification);
        }else chooseProjectToSave();
    }
    void chooseProjectToSave(){
        chooser=std::make_unique<juce::FileChooser>("Enregistrer le projet",juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Mon projet.mvproj"),"*.mvproj");
        chooser->launchAsync(juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::canSelectFiles,[this](const juce::FileChooser& c){
            auto file=c.getResult();if(file!=juce::File()){if(file.getFileExtension().isEmpty())file=file.withFileExtension(".mvproj");if(writeProjectFile(file))videoStatus.setText(juce::String::fromUTF8(u8"Projet enregistr\u00e9 : ")+file.getFileName(),juce::dontSendNotification);}
            chooser.reset();
        });
    }
    void chooseProjectToOpen(){
        chooser=std::make_unique<juce::FileChooser>("Ouvrir un projet",juce::File(),"*.mvproj");
        chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[this](const juce::FileChooser& c){auto file=c.getResult();if(file.existsAsFile())loadProjectFile(file);chooser.reset();});
    }
    void loadProjectFile(const juce::File& file){
        auto data=juce::JSON::parse(file.loadFileAsString());
        if(!data.isObject()){videoStatus.setText(juce::String::fromUTF8(u8"Projet illisible ou endommag\u00e9"),juce::dontSendNotification);return;}
        auto* obj=data.getDynamicObject();auto markers=obj->getProperty("markers");
        markersByVideo.clear();activeMarkerVideoPath.clear();activeMarkerVideoFile={};
        auto savedMarkerSets=obj->getProperty("markerSets");
        if(savedMarkerSets.isArray()) for(int setIndex=0;setIndex<savedMarkerSets.size();++setIndex) {
            auto* markerSet=savedMarkerSets[setIndex].getDynamicObject();
            if(!markerSet)continue;
            const auto path=markerSet->getProperty("path").toString();
            auto values=markerSet->getProperty("markers");
            if(path.isEmpty() || !values.isArray())continue;
            MarkerSnapshot snapshot{};
            for(int note=0;note<MaxNotes;++note)
                if(note<values.size())snapshot[(size_t)note]=parseMarkers(values[note].toString());
            markersByVideo[path]=std::move(snapshot);
        }
        const double savedClipDuration = obj->hasProperty("clipDuration")
                                           ? (double) obj->getProperty("clipDuration") : 2.0;
        clipDuration = juce::jlimit(0.2, 8.0, savedClipDuration);
        const int savedDurationId = juce::roundToInt(clipDuration * 100.0);
        if (clipDurationChoice.getSelectedId() != savedDurationId)
            clipDurationChoice.setSelectedId(savedDurationId, juce::dontSendNotification);
        settings->setValue("clipDuration", clipDuration);
        juce::String videoPath;
        {
            const juce::ScopedLock sl(state->lock);
            state->octaveCount=juce::jlimit(1,MaxOctaves,obj->hasProperty("octaveCount")?(int)obj->getProperty("octaveCount"):1);
            for(int track=0;track<4;++track){state->videoZonesEnabled.store(obj->hasProperty("videoZonesEnabled")?(bool)obj->getProperty("videoZonesEnabled"):settings->getBoolValue("videoZonesEnabled",false));state->videoZoneStart[(size_t)track].store(obj->hasProperty("videoZoneStart"+juce::String(track+1))?(int)obj->getProperty("videoZoneStart"+juce::String(track+1)):settings->getIntValue("videoZoneStart"+juce::String(track+1),24+track*24));state->videoZoneEnd[(size_t)track].store(obj->hasProperty("videoZoneEnd"+juce::String(track+1))?(int)obj->getProperty("videoZoneEnd"+juce::String(track+1)):settings->getIntValue("videoZoneEnd"+juce::String(track+1),47+track*24));state->videoZoneColour[(size_t)track].store(obj->hasProperty("videoZoneColour"+juce::String(track+1))?(int)obj->getProperty("videoZoneColour"+juce::String(track+1)):settings->getIntValue("videoZoneColour"+juce::String(track+1),track));}
            octaveChoice.setSelectedId(state->octaveCount,juce::dontSendNotification);
            settings->setValue("octaveCount",state->octaveCount);
            for(int i=0;i<MaxNotes;++i) state->markers[(size_t)i]=(markers.isArray()&&i<markers.size())?parseMarkers(markers[i].toString()):std::vector<double>{};
            for(auto& video:state->videoMarkers)for(auto& note:video)note.clear();state->videoMarkers[0]=state->markers;
            videoPath=obj->getProperty("video").toString();
            state->playhead=0.0;
            for(int track=0;track<4;++track) {
                const auto patternKey="riffPattern"+juce::String(track+1);
                const auto lengthKey="riffLengths"+juce::String(track+1);
                const juce::String riffPattern=obj->hasProperty(patternKey)?obj->getProperty(patternKey).toString():
                    (track==0?obj->getProperty("riffPattern").toString():juce::String{});
                for(auto& cell:state->riffSteps[(size_t)track]) cell.store(0);
                if(riffPattern.length()<=192 && !obj->hasProperty(lengthKey)) {
                    for(int step=0;step<16;++step) for(int note=0;note<12;++note) {
                        const int oldIndex=step*12+note;
                        state->riffSteps[(size_t)track][(size_t)(step*MaxNotes+note)].store(
                            oldIndex<riffPattern.length() && riffPattern[oldIndex]=='1'?1:0);
                    }
                } else {
                    for(size_t i=0;i<state->riffSteps[(size_t)track].size();++i)
                        state->riffSteps[(size_t)track][i].store(i<(size_t)riffPattern.length() && riffPattern[(int)i]=='1'?1:0);
                }
                juce::StringArray lengthTokens;
                lengthTokens.addTokens(obj->hasProperty(lengthKey)?obj->getProperty(lengthKey).toString():
                    (track==0?obj->getProperty("riffLengths").toString():juce::String{}),",","");
                for(auto& length:state->riffLengths[(size_t)track]) length.store(4);
                for(size_t i=0;i<state->riffLengths[(size_t)track].size() && i<(size_t)lengthTokens.size();++i)
                    state->riffLengths[(size_t)track][i].store(juce::jlimit(1,16,lengthTokens[(int)i].getIntValue()));
                state->trackMuteCC[(size_t)track].store(obj->hasProperty("trackMuteCC"+juce::String(track+1))?
                    (int)obj->getProperty("trackMuteCC"+juce::String(track+1)):-1);
                state->trackMuted[(size_t)track].store(false);
            }
            state->riffNoteLength.store(juce::jlimit(1,16,obj->hasProperty("riffNoteLength")?(int)obj->getProperty("riffNoteLength"):4));
            state->riffBpm.store(juce::jlimit(60,200,obj->hasProperty("riffBpm")?(int)obj->getProperty("riffBpm"):120));
            auto arrangementData=obj->getProperty("arrangementBlocks");
            for(int track=0;track<4;++track) {
                const juce::String row=(arrangementData.isArray() && track<arrangementData.size()) ? arrangementData[track].toString() : juce::String{};
                for(int bar=0;bar<16;++bar) state->arrangementBlocks[(size_t)track][(size_t)bar].store(bar<row.length() && row[bar]=='1');
                state->trackMuted[(size_t)track].store(obj->hasProperty("trackMuted"+juce::String(track+1)) && (bool)obj->getProperty("trackMuted"+juce::String(track+1)));
            }
            state->arrangementLoopStart.store(juce::jlimit(0,15,obj->hasProperty("loopStart")?(int)obj->getProperty("loopStart"):0));
            state->arrangementLoopEnd.store(juce::jlimit(1,16,obj->hasProperty("loopEnd")?(int)obj->getProperty("loopEnd"):16));
            state->arrangementLoopEnabled.store(obj->hasProperty("loopEnabled") && (bool)obj->getProperty("loopEnabled"));
            state->riffPaused.store(false);state->riffPlaying.store(false);state->riffResetCounter.fetch_add(1);
        }
        for(auto& window:riffWindows)if(window)window->syncControls();
        rebuildNoteChoice();
        settings->setValue("input",obj->getProperty("midiInput").toString());settings->setValue("output",obj->getProperty("midiOutput").toString());
        settings->saveIfNeeded();currentProject=(file==recoveryProjectFile()?juce::File{}:file);projectDirty=false;
        auto videoFile=juce::File(videoPath);
        if(videoView){videoView->clearAdditionalVideoTracks();videoView->clearPrimaryVideo();}
        if(videoFile.existsAsFile()) loadVideo(videoFile);
        else {
            {const juce::ScopedLock sl(state->lock);state->file=videoFile;}
            cancelPreload(juce::String::fromUTF8(u8"Vid\u00e9o introuvable. Aucun clip pr\u00e9charg\u00e9."));
            if(outputWindow) outputWindow->clearPreparedClips();
            videoStatus.setText(juce::String::fromUTF8(u8"Vid\u00e9o introuvable : ")+videoPath,juce::dontSendNotification);
        }
        auto extraVideoData=obj->getProperty("additionalVideoTracks");
        if(extraVideoData.isArray() && videoView) {
            for(int i=0;i<extraVideoData.size() && videoView->videoTrackCount()<4;++i) {
                const juce::File extraFile(extraVideoData[i].toString());
                if(extraFile.existsAsFile())videoView->addVideoTrack(extraFile);
            }
        }
        refreshMarkerVideoChoices();
        timeline.refreshHeight(); timelineViewport.setViewPosition(0,0);
        timeline.setDuration(state->duration>0.0?state->duration:60.0);timeline.repaint();refreshMidi();
        resetMarkerHistory();
        if(videoPath.isEmpty()) videoStatus.setText(juce::String::fromUTF8(u8"Projet charg\u00e9 : aucune vid\u00e9o associ\u00e9e"),juce::dontSendNotification);
        else if(!videoFile.existsAsFile()) videoStatus.setText(juce::String::fromUTF8(u8"Projet charg\u00e9, vid\u00e9o introuvable : ")+videoPath,juce::dontSendNotification);
        else videoStatus.setText(juce::String::fromUTF8(u8"Projet charg\u00e9 : ")+file.getFileName(),juce::dontSendNotification);
    }
    void newProjectAction(){
        markersByVideo.clear();activeMarkerVideoPath.clear();activeMarkerVideoFile={};markerVideoFiles.clear();for(auto& video:state->videoMarkers)for(auto& note:video)note.clear();
        videoView->setSelectedVideoTrack(0);
        {const juce::ScopedLock sl(state->lock);
            for(auto& m:state->markers)m.clear();
            state->file={};state->duration=0;state->playhead=0;state->pendingTriggers.clear();state->pendingNoteOffs.clear();
            for(int track=0;track<4;++track){
                for(auto& cell:state->riffSteps[(size_t)track])cell.store(0);
                for(auto& length:state->riffLengths[(size_t)track])length.store(4);
                state->trackMuted[(size_t)track].store(false);
                state->trackMuteCC[(size_t)track].store(-1);
                for(auto& block:state->arrangementBlocks[(size_t)track])block.store(false);
            }
            state->arrangementPositionStep.store(0);state->arrangementLoopStart.store(0);state->arrangementLoopEnd.store(16);
            state->arrangementLoopEnabled.store(false);state->riffPaused.store(false);state->riffPlaying.store(false);state->riffResetCounter.fetch_add(1);
            state->riffNoteLength.store(4);state->riffBpm.store(120);
        }
        for(auto& window:riffWindows)if(window)window->syncControls();
        saveMarkers();
        cancelPreload(juce::String::fromUTF8(u8"Nouveau projet. Aucun clip pr\\u00e9charg\\u00e9."));
        if(outputWindow){outputWindow->stopVideo();outputWindow->clearPreparedClips();}
        if(videoView){videoView->clearAdditionalVideoTracks();videoView->clearPrimaryVideo();}
        timeline.setDuration(60.0);timeline.repaint();arrangementTimeline.repaint();currentProject={};projectDirty=true;
        videoStatus.setText("Nouveau projet",juce::dontSendNotification);writeRecoveryProject();
    }
    void addCurrentMarker()
    {
        int p=noteChoice.getSelectedId()-1;
        if(p<0||p>=state->octaveCount*PitchCount)return;
        double t=videoView->selectedVideoPosition();
        const double previewDuration=videoView->selectedVideoDuration();
        {
            const juce::ScopedLock sl(state->lock);
            if(previewDuration>0.0)state->duration=previewDuration;
            t=juce::jlimit(0.0,state->duration>0.0?state->duration:previewDuration,t);
            auto& v=state->markers[(size_t)p];
            v.clear();
            v.push_back(t);
        }
        saveMarkers(p);
        timeline.repaint();
    }

    void saveMarkers(int changedNote = -1)
    {
        const auto current=snapshotMarkers();
        if(activeMarkerVideoPath.isNotEmpty()){markersByVideo[activeMarkerVideoPath]=current;const int index=markerVideoFiles.indexOf(juce::File(activeMarkerVideoPath));if(index>=0&&index<4){const juce::ScopedLock sl(state->lock);state->videoMarkers[(size_t)index]=current;}}
        if(!markerHistoryInitialized) {
            markerHistoryCurrent=current;
            markerHistoryInitialized=true;
        } else if(current!=markerHistoryCurrent) {
            markerUndoHistory.push_back(markerHistoryCurrent);
            while(markerUndoHistory.size()>100) markerUndoHistory.pop_front();
            markerRedoHistory.clear();
            markerHistoryCurrent=current;
        }
        {
            const juce::ScopedLock sl(state->lock);
            for(int i=0;i<MaxNotes;++i)
                settings->setValue("markers"+juce::String(i),markerString(state->markers[(size_t)i]));
        }
        settings->saveIfNeeded();
        markProjectDirty();

        if(changedNote >= 0 && changedNote < MaxNotes)
        {
            if(outputWindow)
                outputWindow->clearPreparedClip(juce::jmax(0, markerVideoFiles.indexOf(activeMarkerVideoFile)), changedNote);
            // Also invalidate a just-finished job whose UI callback may still be queued.
            if(preloadNoteIndex == changedNote)
                cancelPreload("Marqueur " + noteLabel(changedNote)
                              + juce::String::fromUTF8(u8" modifi\u00e9. Pr\u00e9chargement annul\u00e9."));
            else if(!preloadIsRunning())
                setPreloadMessage(juce::String::fromUTF8(u8"Rep\u00e8re ") + noteLabel(changedNote)
                                  + juce::String::fromUTF8(u8" modifi\u00e9. Clique sur Pr\u00e9charger quand sa position te convient."));
            lastPreloadMessage = {};
        }
    }

    void refreshMidi(){ins=router.inputs();outs=router.outputs();inputBox.clear();outputBox.clear();inputBox.addItem(juce::String::fromUTF8(u8"Choisir une entr\u00e9e..."),1);outputBox.addItem("Choisir une sortie...",1);for(int i=0;i<ins.size();++i)inputBox.addItem(ins.getReference(i).name,i+2);for(int i=0;i<outs.size();++i)outputBox.addItem(outs.getReference(i).name,i+2);
        auto si=settings->getValue("input"),so=settings->getValue("output");for(int i=0;i<ins.size();++i)if(ins.getReference(i).identifier==si)inputBox.setSelectedId(i+2,juce::dontSendNotification);for(int i=0;i<outs.size();++i)if(outs.getReference(i).identifier==so)outputBox.setSelectedId(i+2,juce::dontSendNotification);if(si.isNotEmpty())router.openInput(si);if(so.isNotEmpty())router.openOutput(so);}
    void selectInput(){int i=inputBox.getSelectedId()-2;if(i>=0&&i<ins.size()){auto d=ins.getReference(i);router.openInput(d.identifier);settings->setValue("input",d.identifier);settings->saveIfNeeded();}}
    void selectOutput(){int i=outputBox.getSelectedId()-2;if(i>=0&&i<outs.size()){auto d=outs.getReference(i);router.openOutput(d.identifier);settings->setValue("output",d.identifier);settings->saveIfNeeded();}}
    std::shared_ptr<VideoState> state;MidiRouter router;MarkerTimeline timeline;PinnedWaveform pinnedWaveform; ArrangementTimeline arrangementTimeline{state};std::unique_ptr<VideoOutputView> videoView;juce::Viewport timelineViewport;juce::ThreadPool waveformJobs{1};juce::ThreadPool clipJobs{1};
    std::shared_ptr<ClipPreloadFeedback> preloadFeedback = std::make_shared<ClipPreloadFeedback>();
    double clipDuration = 2.0;
    double preloadProgressValue = 0.0;
    int preloadGeneration = 0;
    int waveformGeneration=0;
    std::vector<double> detectedOnsets;
    int preloadNoteIndex = -1;
    std::vector<int> batchPreloadNotes;
    int batchPreloadPosition = 0;
    bool batchPreloadActive = false;
    juce::String lastPreloadMessage;
    ReadableLookAndFeel readableLookAndFeel;
    juce::ComboBox appearanceBackground,appearanceAccent,pcOctaveChoice,midiVideoChoice;
    juce::ToggleButton pcKeyboardButton;
    std::map<int,int> pcHeldKeys;
    juce::TextButton newProject,openProject,saveProject,saveAsProject,riffButton,effectsButton;
    std::array<std::unique_ptr<RiffSequencerWindow>,4> riffWindows;
     std::unique_ptr<juce::DocumentWindow> encodingDiagnosticWindow;
     juce::TextButton fileMenuButton,effectsMenuButton,settingsMenuButton,markerEditorButton;
     juce::ComboBox markerVideoChoice;
     juce::Array<juce::File> markerVideoFiles;
     std::unique_ptr<MarkerEditorWindow> markerEditorWindow;
    MarkerEditorContent* markerEditorContent=nullptr;
    std::array<juce::TextButton,4> markerVideoButtons;
    vlcplayer::VideoView markerPreview;
    juce::TextButton markerPreviewPlay,markerPreviewPause,markerPreviewStop,compactMarkersButton;
    juce::File activeMarkerVideoFile;
    juce::uint32 lastHandledDetectedMidiMs=0;
     juce::Label volumeLabel;
     juce::Slider volumeSlider;
    std::array<juce::Label,EffectCount> effectNameLabels;
    std::array<MidiLearnButton,EffectCount> effectLearnButtons;
    juce::Label reverbName,stutterName;
    MidiLearnButton reverbLearn,stutterLearn;
    juce::Slider reverbAmountSlider,stutterAmountSlider,reverbSizeSlider,delayAmountSlider,chorusAmountSlider,flangerAmountSlider;
    juce::ToggleButton reverbEnabledButton,delayEnabledButton,chorusEnabledButton,flangerEnabledButton;
    juce::ComboBox reverbStyleBox,bpmBox,divisionBox;
    juce::File currentProject;bool projectDirty=false;juce::uint32 nextAutoSaveMs=0;std::unique_ptr<juce::PropertiesFile> settings;std::unique_ptr<juce::FileChooser> chooser;std::unique_ptr<OutputWindow> outputWindow;
    juce::TextButton videoModeButton,openVideo,addVideoTrackButton,play,pause,stop,panicButton,addMarker,eraseMarker,autoMarkerButton,clearAllMarkersButton,undoMarkersButton,redoMarkersButton,refresh,outputButton,audioOutputButton,preloadClipButton,preloadAllButton,unloadAllButton,localMuteButton,videoReleaseButton,audioReleaseButton;juce::ComboBox noteChoice,clipDurationChoice,inputBox,outputBox,octaveChoice,detectionMode,detectionSensitivity,videoFadeDurationChoice,audioFadeDurationChoice;juce::Label inputLabel,outputLabel,videoStatus,preloadStatusLabel;juce::ProgressBar preloadProgressBar{preloadProgressValue};juce::Array<juce::MidiDeviceInfo> ins,outs;std::unique_ptr<EffectsWindow> effectsWindow;std::unique_ptr<LooperWindow> looperWindow;
};

class MainWindow final : public juce::DocumentWindow {
public:
    MainWindow():DocumentWindow("MIDI Player 4.2",juce::Colour(0xff050705),allButtons){setUsingNativeTitleBar(true);setContentOwned(new MainView(),true);setResizable(true,true);if(auto* display=juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())setBounds(display->userArea);else centreWithSize(1920,1080);}
    void closeButtonPressed() override {juce::JUCEApplication::getInstance()->systemRequestedQuit();}
};
class App final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override{return "MIDI Player 4.2";}
    const juce::String getApplicationVersion() override{return "4.2.0";}
    bool moreThanOneInstanceAllowed() override{return false;}
    void initialise(const juce::String&) override {window=std::make_unique<MainWindow>();window->setVisible(true);window->toFront(true);}
    void shutdown() override {window.reset();}
private:std::unique_ptr<MainWindow> window;
};
}
START_JUCE_APPLICATION(App)
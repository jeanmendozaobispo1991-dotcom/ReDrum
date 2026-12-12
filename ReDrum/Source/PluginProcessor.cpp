#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <set>

ReDrumProcessor::ReDrumProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      juce::Thread ("ReDrum analisis"),
      apvts (*this, nullptr, "PARAMS", createLayout())
{
    formats.registerBasicFormats();
    monitorParam = apvts.getRawParameterValue ("monitor");
    levelParam   = apvts.getRawParameterValue ("level");
    followParam  = apvts.getRawParameterValue ("follow");
}

ReDrumProcessor::~ReDrumProcessor()
{
    stopThread (5000);
    cancelPendingUpdate();
}

juce::AudioProcessorValueTreeState::ParameterLayout ReDrumProcessor::createLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> p;
    p.push_back (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "monitor", 1 }, "Escuchar",
                                                               juce::StringArray { "Original", "Nuevo" }, 1));
    p.push_back (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "level", 1 }, "Volumen",
                                                              juce::NormalisableRange<float> (-36.0f, 6.0f, 0.1f), 0.0f,
                                                              juce::AudioParameterFloatAttributes().withLabel ("dB")));
    p.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "follow", 1 }, "Seguir al DAW", true));
    return { p.begin(), p.end() };
}

bool ReDrumProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::stereo() && out != juce::AudioChannelSet::mono()) return false;
    return layouts.getMainInputChannelSet().isDisabled() || layouts.getMainInputChannelSet() == out;
}

void ReDrumProcessor::prepareToPlay (double sampleRate, int)
{
    if (std::abs (hostRate.load() - sampleRate) > 0.5 || (playOriginal == nullptr && hasLoop()))
    {
        hostRate = sampleRate;
        rebuildPlayBuffers();
    }
    hostRate = sampleRate;
}

void ReDrumProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    for (int ch = getTotalNumInputChannels(); ch < getTotalNumOutputChannels(); ++ch)
        buffer.clear (ch, 0, n);

    bool hostPlaying = false;
    juce::int64 hostPos = 0;
    if (auto* ph = getPlayHead())
        if (auto pos = ph->getPosition())
        {
            hostPlaying = pos->getIsPlaying();
            if (auto t = pos->getTimeInSamples()) hostPos = *t;
            if (auto b = pos->getBpm()) hostBpm = *b;
        }

    const bool follow = followParam->load() > 0.5f;
    const float level = juce::Decibels::decibelsToGain (levelParam->load(), -36.0f);
    const bool showNew = monitorParam->load() > 0.5f;

    const juce::SpinLock::ScopedTryLockType lock (playLock);
    if (! lock.isLocked()) return;

    auto* src = showNew && playRendered != nullptr ? playRendered.get() : playOriginal.get();
    const bool active = (follow && hostPlaying) || playing.load();
    if (src != nullptr && src->getNumSamples() > 0 && active)
    {
        const juce::int64 len = src->getNumSamples();
        juce::int64 start = (follow && hostPlaying) ? ((hostPos % len) + len) % len : playPos;
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        {
            const float* in = src->getReadPointer (std::min (ch, src->getNumChannels() - 1));
            float* out = buffer.getWritePointer (ch);
            juce::int64 p = start;
            for (int i = 0; i < n; ++i)
            {
                out[i] += in[p] * level;
                if (++p >= len) p = 0;
            }
        }
        playPos = (start + n) % len;
        displayPos = playPos;
    }

    if (playAudition != nullptr && auditionPos < playAudition->getNumSamples())
    {
        const int count = (int) std::min<juce::int64> (n, playAudition->getNumSamples() - auditionPos);
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            buffer.addFrom (ch, 0, *playAudition, std::min (ch, playAudition->getNumChannels() - 1), (int) auditionPos, count, level);
        auditionPos += count;
    }
}

// ---------------------------------------------------------------------------

bool ReDrumProcessor::loadAudio (const juce::File& f, juce::AudioBuffer<float>& out, double& rate,
                                 juce::String& error, double maxSeconds)
{
    std::unique_ptr<juce::AudioFormatReader> r (formats.createReaderFor (f));
    if (r == nullptr) { error = "No se pudo abrir " + f.getFileName() + " (usa WAV, AIFF, FLAC, OGG o MP3)"; return false; }
    if (r->lengthInSamples <= 0) { error = f.getFileName() + " esta vacio"; return false; }
    const auto maxLen = (juce::int64) (maxSeconds * r->sampleRate);
    if (r->lengthInSamples > maxLen)
    {
        error = f.getFileName() + " es muy largo (maximo " + juce::String ((int) maxSeconds) + " s)";
        return false;
    }
    const int chans = (int) std::min<unsigned int> (2, r->numChannels);
    out.setSize (chans, (int) r->lengthInSamples);
    r->read (&out, 0, out.getNumSamples(), 0, true, chans > 1);
    rate = r->sampleRate;
    return true;
}

bool ReDrumProcessor::loadLoop (const juce::File& file, juce::String& error)
{
    juce::AudioBuffer<float> buf;
    double rate = 44100;
    if (! loadAudio (file, buf, rate, error, 60.0)) return false;
    loopFile = file;
    loop = std::move (buf);
    loopRate = rate;
    analysis = {};
    rendered.setSize (0, 0);
    slots.clear();
    rebuildPlayBuffers();
    sendChangeMessage();
    startAnalysis();
    return true;
}

void ReDrumProcessor::startAnalysis()
{
    if (! hasLoop()) return;
    stopThread (5000);
    analysisInput.setSize (1, loop.getNumSamples());
    analysisInput.clear();
    for (int ch = 0; ch < loop.getNumChannels(); ++ch)
        analysisInput.addFrom (0, 0, loop, ch, 0, loop.getNumSamples(), 1.0f / (float) loop.getNumChannels());
    analysisSettings = settings;
    analysing = true;
    sendChangeMessage();
    startThread();
}

void ReDrumProcessor::run()
{
    auto result = std::make_unique<redrum::Analysis> (
        redrum::analyse (analysisInput, loopRate, analysisSettings, [this] { return threadShouldExit(); }));
    if (threadShouldExit()) { analysing = false; return; }
    {
        const juce::ScopedLock sl (resultLock);
        pendingResult = std::move (result);
    }
    triggerAsyncUpdate();
}

void ReDrumProcessor::handleAsyncUpdate()
{
    std::unique_ptr<redrum::Analysis> result;
    {
        const juce::ScopedLock sl (resultLock);
        result = std::move (pendingResult);
    }
    analysing = false;
    if (result != nullptr) applyAnalysis (std::move (*result), true);
    sendChangeMessage();
}

void ReDrumProcessor::applyAnalysis (redrum::Analysis result, bool keepSamples)
{
    auto old = std::move (slots);
    slots.clear();
    analysis = std::move (result);
    std::vector<bool> used (old.size(), false);
    for (auto& s : analysis.sounds)
    {
        Slot slot;
        slot.label = s.label;
        slot.category = s.category;
        // si antes ya habia un sample para un sonido con el mismo nombre, se conserva
        if (keepSamples)
            for (size_t i = 0; i < old.size(); ++i)
                if (! used[i] && old[i].hasSample() && old[i].label == s.label)
                {
                    slot.file = old[i].file; slot.sample = std::move (old[i].sample);
                    slot.sampleRate = old[i].sampleRate; slot.volume = old[i].volume;
                    used[i] = true; break;
                }
        slots.push_back (std::move (slot));
    }
    rerender();
}

bool ReDrumProcessor::loadSlotSample (int s, const juce::File& file, juce::String& error)
{
    if (s < 0 || s >= (int) slots.size()) return false;
    juce::AudioBuffer<float> buf; double rate = 44100;
    if (! loadAudio (file, buf, rate, error, 20.0)) return false;
    slots[(size_t) s].file = file;
    slots[(size_t) s].sample = std::move (buf);
    slots[(size_t) s].sampleRate = rate;
    rerender();
    return true;
}

void ReDrumProcessor::clearSlotSample (int s)
{
    if (s < 0 || s >= (int) slots.size()) return;
    slots[(size_t) s].file = juce::File();
    slots[(size_t) s].sample.setSize (0, 0);
    rerender();
}

void ReDrumProcessor::setSlotVolume (int s, float v)
{
    if (s < 0 || s >= (int) slots.size()) return;
    slots[(size_t) s].volume = v;
    rerender();
}

juce::String ReDrumProcessor::categoryFromLabel (const juce::String& label)
{
    for (auto& c : redrum::categoryNames())
        if (label.startsWithIgnoreCase (c)) return c;
    return "Percusion";
}

void ReDrumProcessor::setSlotLabel (int s, const juce::String& label)
{
    if (s < 0 || s >= (int) slots.size()) return;
    slots[(size_t) s].label = label;
    slots[(size_t) s].category = categoryFromLabel (label);
    if (s < (int) analysis.sounds.size())
    {
        analysis.sounds[(size_t) s].label = label;
        analysis.sounds[(size_t) s].category = slots[(size_t) s].category;
    }
    sendChangeMessage();
}

void ReDrumProcessor::setHitSound (int hit, int sound)
{
    if (hit < 0 || hit >= (int) analysis.hits.size() || sound < 0 || sound >= (int) analysis.sounds.size()) return;
    analysis.hits[(size_t) hit].sound = sound;
    redrum::updateCounts (analysis);
    rerender();
}

void ReDrumProcessor::removeHit (int hit)
{
    if (hit < 0 || hit >= (int) analysis.hits.size()) return;
    analysis.hits.erase (analysis.hits.begin() + hit);
    redrum::updateCounts (analysis);
    rerender();
}

void ReDrumProcessor::moveHit (int hit, juce::int64 newPosition, int newSound)
{
    if (hit < 0 || hit >= (int) analysis.hits.size() || newSound < 0 || newSound >= (int) analysis.sounds.size()) return;
    auto h = analysis.hits[(size_t) hit];
    analysis.hits.erase (analysis.hits.begin() + hit);
    h.position = juce::jlimit<juce::int64> (0, std::max<juce::int64> (0, analysis.length - 1), newPosition);
    h.sound = newSound;
    auto it = std::upper_bound (analysis.hits.begin(), analysis.hits.end(), h,
                                [] (const redrum::Hit& a, const redrum::Hit& b) { return a.position < b.position; });
    analysis.hits.insert (it, h);
    redrum::updateCounts (analysis);
    rerender();
}

void ReDrumProcessor::addHit (juce::int64 position, int sound)
{
    if (sound < 0 || sound >= (int) analysis.sounds.size()) return;
    redrum::Hit h;
    h.position = juce::jlimit<juce::int64> (0, std::max<juce::int64> (0, analysis.length - 1), position);
    h.sound = sound;
    h.gain = 0.8f;
    auto it = std::upper_bound (analysis.hits.begin(), analysis.hits.end(), h,
                                [] (const redrum::Hit& a, const redrum::Hit& b) { return a.position < b.position; });
    analysis.hits.insert (it, h);
    redrum::updateCounts (analysis);
    rerender();
}

bool ReDrumProcessor::hasRendered() const
{
    for (auto& s : slots) if (s.hasSample()) return true;
    return false;
}

void ReDrumProcessor::rerender()
{
    if (! hasLoop() || analysis.sounds.empty())
    {
        rendered.setSize (0, 0);
    }
    else
    {
        std::vector<redrum::Replacement> reps (slots.size());
        for (size_t i = 0; i < slots.size(); ++i)
            reps[i] = { slots[i].hasSample() ? &slots[i].sample : nullptr, slots[i].sampleRate, slots[i].volume };
        rendered = redrum::render (analysis, reps, loopRate, useDynamics, wrapTails);
    }
    rebuildPlayBuffers();
    sendChangeMessage();
}

void ReDrumProcessor::rebuildPlayBuffers()
{
    const double rate = hostRate.load();
    std::unique_ptr<juce::AudioBuffer<float>> orig, rend;
    if (hasLoop()) orig = std::make_unique<juce::AudioBuffer<float>> (redrum::resample (loop, loopRate, rate));
    if (rendered.getNumSamples() > 0 && hasRendered())
        rend = std::make_unique<juce::AudioBuffer<float>> (redrum::resample (rendered, loopRate, rate));
    {
        const juce::SpinLock::ScopedLockType sl (playLock);
        std::swap (playOriginal, orig);
        std::swap (playRendered, rend);
        const juce::int64 len = playOriginal != nullptr ? playOriginal->getNumSamples() : 0;
        if (len > 0) playPos %= len; else playPos = 0;
    }
    // los buffers viejos se liberan aqui, fuera del hilo de audio
}

void ReDrumProcessor::setAudition (const juce::AudioBuffer<float>& buffer, double rate)
{
    auto b = std::make_unique<juce::AudioBuffer<float>> (redrum::resample (buffer, rate, hostRate.load()));
    auditionStemIndex = -1;
    {
        const juce::SpinLock::ScopedLockType sl (playLock);
        std::swap (playAudition, b);
        auditionPos = 0;
    }
}

void ReDrumProcessor::auditionStem (int stem)
{
    if (! hasStems() || stem < 0 || stem >= redrum::numStems) return;
    if (auditionStemIndex == stem)
    {
        const juce::SpinLock::ScopedLockType sl (playLock);
        auditionPos = playAudition != nullptr ? playAudition->getNumSamples() : 0;
        auditionStemIndex = -1;
        return;
    }
    setAudition (analysis.stems[(size_t) stem], loopRate);
    auditionStemIndex = stem;
}

int ReDrumProcessor::getAuditionStem()
{
    const juce::SpinLock::ScopedLockType sl (playLock);
    if (playAudition == nullptr || auditionPos >= playAudition->getNumSamples()) auditionStemIndex = -1;
    return auditionStemIndex;
}

bool ReDrumProcessor::exportStems (const juce::File& folder)
{
    if (! hasStems()) return false;
    folder.createDirectory();
    const char* names[] = { "Kick", "Snare", "HiHats", "Percusion", "Resto" };
    const auto base = loopFile.getFileNameWithoutExtension().replaceCharacters (" ", "_");
    juce::WavAudioFormat wav;
    for (int s = 0; s < redrum::numStems; ++s)
    {
        auto f = folder.getChildFile (base + "_stem_" + names[s] + ".wav");
        f.deleteFile();
        const auto& b = analysis.stems[(size_t) s];
        std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (f), loopRate, 1, 24, {}, 0));
        if (w == nullptr || ! w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples())) return false;
    }
    return true;
}

void ReDrumProcessor::auditionOriginal (int s)
{
    auto ex = redrum::extractExample (analysis, loop, s);
    if (ex.getNumSamples() > 0) setAudition (ex, loopRate);
}

void ReDrumProcessor::auditionSample (int s)
{
    if (s >= 0 && s < (int) slots.size() && slots[(size_t) s].hasSample())
    {
        juce::AudioBuffer<float> b (slots[(size_t) s].sample);
        b.applyGain (slots[(size_t) s].volume);
        setAudition (b, slots[(size_t) s].sampleRate);
    }
}

void ReDrumProcessor::setPlaying (bool shouldPlay)
{
    if (shouldPlay && ! playing.load())
    {
        const juce::SpinLock::ScopedLockType sl (playLock);
        playPos = 0;
    }
    playing = shouldPlay;
}

double ReDrumProcessor::getPlayPositionSeconds() const
{
    return (double) displayPos.load() / hostRate.load();
}

double ReDrumProcessor::suggestedBpm() const
{
    if (hostBpm.load() > 0) return hostBpm.load();
    if (! hasLoop()) return 120.0;
    // el loop suele durar 1, 2, 4 u 8 compases de 4/4: elegir el tempo mas razonable
    const double seconds = loop.getNumSamples() / loopRate;
    double best = 120.0, bestScore = 1e9;
    for (int bars : { 1, 2, 4, 8, 16 })
    {
        const double bpm = bars * 4 * 60.0 / seconds;
        const double score = std::abs (std::log (bpm / 110.0));
        if (bpm >= 60 && bpm <= 200 && score < bestScore) { bestScore = score; best = bpm; }
    }
    return std::round (best * 100.0) / 100.0;
}

bool ReDrumProcessor::exportWav (const juce::File& file)
{
    if (rendered.getNumSamples() == 0) return false;
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (file), loopRate,
                                                                     (unsigned int) rendered.getNumChannels(), 24, {}, 0));
    if (w == nullptr) return false;
    return w->writeFromAudioSampleBuffer (rendered, 0, rendered.getNumSamples());
}

bool ReDrumProcessor::exportMidi (const juce::File& file, double bpm)
{
    if (analysis.hits.empty()) return false;
    bpm = juce::jlimit (20.0, 400.0, bpm);
    constexpr int ppq = 960;
    juce::MidiMessageSequence seq;
    seq.addEvent (juce::MidiMessage::tempoMetaEvent ((int) std::lround (60000000.0 / bpm)), 0);
    seq.addEvent (juce::MidiMessage::timeSignatureMetaEvent (4, 4), 0);

    // nota de cada casilla (General MIDI); casillas repetidas usan notas libres desde 60
    std::vector<int> notes (slots.size());
    std::set<int> taken;
    int nextFree = 60;
    for (size_t i = 0; i < slots.size(); ++i)
    {
        int n = redrum::midiNoteFor (slots[i].category);
        if (taken.count (n) > 0) { while (taken.count (nextFree) > 0) ++nextFree; n = nextFree; }
        taken.insert (n);
        notes[i] = n;
    }
    for (size_t i = 0; i < slots.size(); ++i)
        seq.addEvent (juce::MidiMessage::textMetaEvent (3, slots[i].label + " = " + juce::MidiMessage::getMidiNoteName (notes[i], true, true, 3)), 0);

    for (auto& h : analysis.hits)
    {
        if (h.sound < 0 || h.sound >= (int) notes.size()) continue;
        const double ticks = (double) h.position / loopRate * bpm / 60.0 * ppq;
        const auto vel = (juce::uint8) juce::jlimit (1, 127, (int) std::lround ((useDynamics ? h.gain : 1.0f) * 127.0f));
        seq.addEvent (juce::MidiMessage::noteOn (10, notes[(size_t) h.sound], vel), ticks);
        seq.addEvent (juce::MidiMessage::noteOff (10, notes[(size_t) h.sound]), ticks + ppq / 4.0);
    }
    seq.updateMatchedPairs();
    juce::MidiFile mf;
    mf.setTicksPerQuarterNote (ppq);
    mf.addTrack (seq);
    file.deleteFile();
    juce::FileOutputStream os (file);
    return os.openedOk() && mf.writeTo (os);
}

juce::File ReDrumProcessor::writeTempWav()
{
    auto name = loopFile.getFileNameWithoutExtension().replaceCharacters (" ", "_") + "_ReDrum.wav";
    auto f = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ReDrum").getChildFile (name);
    f.getParentDirectory().createDirectory();
    return exportWav (f) ? f : juce::File();
}

juce::File ReDrumProcessor::writeTempMidi (double bpm)
{
    auto name = loopFile.getFileNameWithoutExtension().replaceCharacters (" ", "_") + "_ReDrum.mid";
    auto f = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ReDrum").getChildFile (name);
    f.getParentDirectory().createDirectory();
    return exportMidi (f, bpm) ? f : juce::File();
}

// ---------------------------------------------------------------------------
// Estado: se guarda con el proyecto del DAW (rutas, casillas y golpes editados).

void ReDrumProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    juce::ValueTree state ("REDRUM");
    state.setProperty ("version", 1, nullptr);
    state.appendChild (apvts.copyState(), nullptr);
    state.setProperty ("loop", loopFile.getFullPathName(), nullptr);
    state.setProperty ("sensitivity", settings.sensitivity, nullptr);
    state.setProperty ("separation", settings.separation, nullptr);
    state.setProperty ("split", settings.splitSimultaneous, nullptr);
    state.setProperty ("stems", settings.separateStems, nullptr);
    state.setProperty ("refit", settings.refitByRepetition, nullptr);
    state.setProperty ("dynamics", useDynamics, nullptr);
    state.setProperty ("wrap", wrapTails, nullptr);

    juce::ValueTree sounds ("SOUNDS");
    for (size_t i = 0; i < slots.size(); ++i)
    {
        juce::ValueTree s ("SOUND");
        s.setProperty ("label", slots[i].label, nullptr);
        s.setProperty ("category", slots[i].category, nullptr);
        s.setProperty ("file", slots[i].file.getFullPathName(), nullptr);
        s.setProperty ("volume", slots[i].volume, nullptr);
        sounds.appendChild (s, nullptr);
    }
    state.appendChild (sounds, nullptr);

    juce::String hits;
    for (auto& h : analysis.hits)
        hits << juce::String (h.position) << ":" << h.sound << ":" << juce::String (h.gain, 3) << ";";
    state.setProperty ("hits", hits, nullptr);
    state.setProperty ("analysisRate", analysis.sampleRate, nullptr);

    if (auto xml = state.createXml()) copyXmlToBinary (*xml, destData);
}

void ReDrumProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);
    if (xml == nullptr) return;
    auto state = juce::ValueTree::fromXml (*xml);
    if (! state.hasType ("REDRUM")) return;

    if (auto p = state.getChildWithName (apvts.state.getType()); p.isValid()) apvts.replaceState (p);
    settings.sensitivity = (float) state.getProperty ("sensitivity", 0.5f);
    settings.separation = (float) state.getProperty ("separation", 0.4f);
    settings.splitSimultaneous = (bool) state.getProperty ("split", true);
    settings.separateStems = (bool) state.getProperty ("stems", true);
    settings.refitByRepetition = (bool) state.getProperty ("refit", true);
    useDynamics = (bool) state.getProperty ("dynamics", true);
    wrapTails = (bool) state.getProperty ("wrap", true);

    juce::File lf (state.getProperty ("loop").toString());
    juce::String err;
    juce::AudioBuffer<float> buf; double rate = 44100;
    if (lf.getFullPathName().isEmpty() || ! loadAudio (lf, buf, rate, err, 60.0)) { sendChangeMessage(); return; }
    loopFile = lf; loop = std::move (buf); loopRate = rate;

    redrum::Analysis a;
    a.sampleRate = loopRate;
    a.length = loop.getNumSamples();
    slots.clear();
    for (auto s : state.getChildWithName ("SOUNDS"))
    {
        redrum::Sound so;
        so.label = s.getProperty ("label").toString();
        so.category = s.getProperty ("category").toString();
        a.sounds.push_back (so);
        Slot slot;
        slot.label = so.label; slot.category = so.category;
        slot.volume = (float) s.getProperty ("volume", 1.0f);
        juce::File sf (s.getProperty ("file").toString());
        if (sf.existsAsFile())
        {
            juce::String e;
            if (loadAudio (sf, slot.sample, slot.sampleRate, e, 20.0)) slot.file = sf;
        }
        slots.push_back (std::move (slot));
    }
    for (auto& tok : juce::StringArray::fromTokens (state.getProperty ("hits").toString(), ";", ""))
    {
        auto parts = juce::StringArray::fromTokens (tok, ":", "");
        if (parts.size() != 3) continue;
        redrum::Hit h;
        h.position = parts[0].getLargeIntValue();
        h.sound = parts[1].getIntValue();
        h.gain = parts[2].getFloatValue();
        if (h.sound >= 0 && h.sound < (int) a.sounds.size() && h.position < a.length) a.hits.push_back (h);
    }
    redrum::updateCounts (a);
    analysis = std::move (a);
    rerender();
}

juce::AudioProcessorEditor* ReDrumProcessor::createEditor() { return new ReDrumEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ReDrumProcessor(); }

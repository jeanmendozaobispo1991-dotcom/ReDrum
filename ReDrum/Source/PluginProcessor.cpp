#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "ReDrumLibrary.h"
#include <set>

ReDrumProcessor::ReDrumProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      juce::Thread ("ReDrum rehecho"),
      apvts (*this, nullptr, "PARAMS", createLayout())
{
    formats.registerBasicFormats();
    monitorParam = apvts.getRawParameterValue ("monitor");
    levelParam   = apvts.getRawParameterValue ("level");
    followParam  = apvts.getRawParameterValue ("follow");
}

ReDrumProcessor::~ReDrumProcessor()
{
    stopThread (10000);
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
    const bool changed = std::abs (hostRate.load() - sampleRate) > 0.5;
    hostRate = sampleRate;
    if (changed || (playOriginal == nullptr && hasLoop())) rebuildPlayBuffers();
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
        const juce::int64 start = (follow && hostPlaying) ? ((hostPos % len) + len) % len : playPos;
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
    if (r->lengthInSamples > (juce::int64) (maxSeconds * r->sampleRate))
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
    loopMono.assign ((size_t) loop.getNumSamples(), 0.0f);
    for (int ch = 0; ch < loop.getNumChannels(); ++ch)
        for (int i = 0; i < loop.getNumSamples(); ++i) loopMono[(size_t) i] += loop.getSample (ch, i) / (float) loop.getNumChannels();
    result = {};
    analysis = {};
    slots.clear();
    rendered.setSize (0, 0);
    renderedMono.clear();
    rebuildPlayBuffers();
    sendChangeMessage();
    startRebuild();
    return true;
}

int ReDrumProcessor::addSamples (const juce::Array<juce::File>& items)
{
    int added = 0;
    auto addOne = [&] (const juce::File& f)
    {
        if (! f.hasFileExtension ("wav;aif;aiff;flac;ogg;mp3")) return;
        if (sampleFiles.contains (f)) return;
        sampleFiles.add (f);
        ++added;
    };
    for (auto& f : items)
    {
        if (f.isDirectory())
            for (auto& c : f.findChildFiles (juce::File::findFiles, true, "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3")) addOne (c);
        else addOne (f);
    }
    if (added > 0) { sendChangeMessage(); startRebuild(); }
    return added;
}

void ReDrumProcessor::clearSamples()
{
    sampleFiles.clear();
    sendChangeMessage();
    startRebuild();
}

void ReDrumProcessor::setIncludeLibrary (bool b)
{
    if (includeLibrary == b) return;
    includeLibrary = b;
    startRebuild();
}

void ReDrumProcessor::setProgress (const juce::String& text)
{
    const juce::ScopedLock sl (jobLock);
    progressText = text;
}

juce::String ReDrumProcessor::getProgressText()
{
    const juce::ScopedLock sl (jobLock);
    return progressText;
}

void ReDrumProcessor::startRebuild()
{
    if (! hasLoop()) return;
    stopThread (10000);
    for (size_t i = 0; i < slots.size(); ++i) savedVolumes[slots[i].label] = slots[i].volume;
    jobLoop = loopMono;
    jobRate = loopRate;
    jobFiles = sampleFiles;
    jobLibrary = includeLibrary;
    jobSettings = settings;
    lastError.clear();
    setProgress ("Preparando...");
    working = true;
    sendChangeMessage();
    startThread();
}

void ReDrumProcessor::run()
{
    auto res = std::make_unique<redrum::RebuildResult>();
    auto exit = [this] { return threadShouldExit(); };
    auto finish = [&]
    {
        {
            const juce::ScopedLock sl (jobLock);
            pendingResult = std::move (res);
        }
        triggerAsyncUpdate();
    };

    setProgress ("Cargando samples...");
    redrum::SampleSet set;
    set.sampleRate = jobRate;
    if (jobLibrary)
    {
        juce::FlacAudioFormat flac;
        for (int i = 0; i < ReDrumLibrary::namedResourceListSize; ++i)
        {
            if (threadShouldExit()) return;
            int size = 0;
            const char* data = ReDrumLibrary::getNamedResource (ReDrumLibrary::namedResourceList[i], size);
            if (data == nullptr) continue;
            std::unique_ptr<juce::AudioFormatReader> r (flac.createReaderFor (new juce::MemoryInputStream (data, (size_t) size, false), true));
            if (r == nullptr) continue;
            juce::AudioBuffer<float> b ((int) r->numChannels, (int) r->lengthInSamples);
            r->read (&b, 0, b.getNumSamples(), 0, true, true);
            set.add (ReDrumLibrary::getNamedResourceOriginalFilename (ReDrumLibrary::namedResourceList[i]), b, r->sampleRate, true);
        }
    }
    for (auto& f : jobFiles)
    {
        if (threadShouldExit()) return;
        std::unique_ptr<juce::AudioFormatReader> r (formats.createReaderFor (f));
        if (r == nullptr || r->lengthInSamples <= 0 || r->lengthInSamples > (juce::int64) (20.0 * r->sampleRate)) continue;
        juce::AudioBuffer<float> b ((int) r->numChannels, (int) r->lengthInSamples);
        r->read (&b, 0, b.getNumSamples(), 0, true, true);
        set.add (f.getFileName(), b, r->sampleRate, false);
    }
    set.sortByName();
    if (set.arts.empty())
    {
        res->sampleRate = jobRate;
        res->length = (juce::int64) jobLoop.size();
        res->log = "sin samples";
        finish();
        return;
    }

    *res = redrum::rebuild (jobLoop, jobRate, set, jobSettings, exit, [this] (const juce::String& s) { setProgress (s); });
    if (threadShouldExit()) return;
    setProgress ("Armando el loop nuevo...");
    auto out = redrum::renderRebuild (*res, jobLoop, jobSettings);
    if (threadShouldExit()) return;
    res->missing = redrum::findMissing (*res, jobLoop, out);
    // guardamos que articulacion usa cada instrumento en el registro
    juce::StringArray names;
    for (auto& a : set.arts) names.add (a.name + (a.fromLibrary ? "|lib" : "|tuyo"));
    res->log = names.joinIntoString ("\n") + "\n--\n" + res->log;
    finish();
}

void ReDrumProcessor::handleAsyncUpdate()
{
    std::unique_ptr<redrum::RebuildResult> res;
    {
        const juce::ScopedLock sl (jobLock);
        res = std::move (pendingResult);
    }
    working = false;
    if (res == nullptr) { sendChangeMessage(); return; }
    result = std::move (*res);
    if (! result.valid())
        lastError = sampleFiles.isEmpty() && ! includeLibrary ? "Agrega tus samples o activa la biblioteca incluida"
                                                                : "No se pudo rehacer el loop con estos samples";
    // volumenes que el usuario ya habia ajustado
    for (auto& in : result.insts)
        if (auto it = savedVolumes.find (in.name); it != savedVolumes.end()) in.volume = it->second;
    // golpes editados guardados en el proyecto
    if (pendingHitsState.isNotEmpty() && result.valid())
    {
        std::vector<redrum::RebuildHit> restored;
        bool ok = true;
        for (auto& tok : juce::StringArray::fromTokens (pendingHitsState, ";", ""))
        {
            auto parts = juce::StringArray::fromTokens (tok, "|", "");
            if (parts.size() != 3) continue;
            int inst = -1;
            for (int i = 0; i < (int) result.insts.size(); ++i) if (result.insts[(size_t) i].name == parts[1]) inst = i;
            if (inst < 0) { ok = false; break; }
            restored.push_back ({ parts[0].getDoubleValue(), inst, parts[2].getFloatValue() });
        }
        if (ok && ! restored.empty()) result.hits = std::move (restored);
        pendingHitsState.clear();
    }
    sortHits();
    syncView();
    rerender();
}

void ReDrumProcessor::sortHits()
{
    std::stable_sort (result.hits.begin(), result.hits.end(), [] (const redrum::RebuildHit& a, const redrum::RebuildHit& b)
    {
        return a.time < b.time || (a.time == b.time && a.inst < b.inst);
    });
}

void ReDrumProcessor::syncView()
{
    analysis = {};
    analysis.sampleRate = loopRate;
    analysis.length = loop.getNumSamples();
    slots.clear();
    // de que sample sale cada instrumento: el registro empieza con "nombre|origen" en orden
    juce::StringArray artNames;
    for (auto& line : juce::StringArray::fromLines (result.log.upToFirstOccurrenceOf ("\n--\n", false, false)))
        if (line.isNotEmpty()) artNames.add (line);
    for (auto& in : result.insts)
    {
        redrum::Sound so;
        so.label = in.name;
        so.category = in.family;
        analysis.sounds.push_back (so);
        Slot s;
        s.label = in.name;
        s.category = in.family;
        s.volume = in.volume;
        if (in.art >= 0 && in.art < artNames.size())
        {
            s.sampleName = artNames[in.art].upToFirstOccurrenceOf ("|", false, false);
            s.fromLibrary = artNames[in.art].endsWith ("|lib");
        }
        slots.push_back (s);
    }
    for (auto& h : result.hits)
    {
        redrum::Hit vh;
        vh.position = (juce::int64) std::llround (h.time * loopRate);
        vh.sound = h.inst;
        vh.gain = h.rel;
        analysis.hits.push_back (vh);
    }
    redrum::updateCounts (analysis);
}

void ReDrumProcessor::rerender()
{
    if (! hasLoop() || ! result.valid())
    {
        rendered.setSize (0, 0);
        renderedMono.clear();
    }
    else
    {
        renderedMono = redrum::renderRebuild (result, loopMono, settings);
        result.missing = redrum::findMissing (result, loopMono, renderedMono);
        rendered.setSize (2, (int) renderedMono.size());
        for (int ch = 0; ch < 2; ++ch)
            for (size_t i = 0; i < renderedMono.size(); ++i) rendered.setSample (ch, (int) i, renderedMono[i]);
    }
    rebuildPlayBuffers();
    sendChangeMessage();
}

// ---- edicion ----
void ReDrumProcessor::setSlotVolume (int s, float v)
{
    if (s < 0 || s >= (int) result.insts.size()) return;
    result.insts[(size_t) s].volume = v;
    slots[(size_t) s].volume = v;
    rerender();
}

void ReDrumProcessor::setHitSound (int hit, int sound)
{
    if (hit < 0 || hit >= (int) result.hits.size() || sound < 0 || sound >= (int) result.insts.size()) return;
    result.hits[(size_t) hit].inst = sound;
    sortHits(); syncView(); rerender();
}

void ReDrumProcessor::removeHit (int hit)
{
    if (hit < 0 || hit >= (int) result.hits.size()) return;
    result.hits.erase (result.hits.begin() + hit);
    syncView(); rerender();
}

void ReDrumProcessor::addHit (juce::int64 position, int sound)
{
    if (sound < 0 || sound >= (int) result.insts.size()) return;
    result.hits.push_back ({ (double) position / loopRate, sound, 0.8f });
    sortHits(); syncView(); rerender();
}

void ReDrumProcessor::moveHit (int hit, juce::int64 newPosition, int newSound)
{
    if (hit < 0 || hit >= (int) result.hits.size() || newSound < 0 || newSound >= (int) result.insts.size()) return;
    result.hits[(size_t) hit].time = juce::jlimit (0.0, (double) loop.getNumSamples() / loopRate, (double) newPosition / loopRate);
    result.hits[(size_t) hit].inst = newSound;
    sortHits(); syncView(); rerender();
}

// ---- reproduccion ----
void ReDrumProcessor::rebuildPlayBuffers()
{
    const double rate = hostRate.load();
    std::unique_ptr<juce::AudioBuffer<float>> orig, rend;
    if (hasLoop()) orig = std::make_unique<juce::AudioBuffer<float>> (redrum::resample (loop, loopRate, rate));
    if (hasRendered()) rend = std::make_unique<juce::AudioBuffer<float>> (redrum::resample (rendered, loopRate, rate));
    {
        const juce::SpinLock::ScopedLockType sl (playLock);
        std::swap (playOriginal, orig);
        std::swap (playRendered, rend);
        const juce::int64 len = playOriginal != nullptr ? playOriginal->getNumSamples() : 0;
        if (len > 0) playPos %= len; else playPos = 0;
    }
}

void ReDrumProcessor::setAudition (const juce::AudioBuffer<float>& buffer, double rate)
{
    auto b = std::make_unique<juce::AudioBuffer<float>> (redrum::resample (buffer, rate, hostRate.load()));
    const juce::SpinLock::ScopedLockType sl (playLock);
    std::swap (playAudition, b);
    auditionPos = 0;
}

void ReDrumProcessor::stopAudition()
{
    const juce::SpinLock::ScopedLockType sl (playLock);
    auditionPos = playAudition != nullptr ? playAudition->getNumSamples() : 0;
}

void ReDrumProcessor::auditionOriginal (int s)
{
    if (! hasLoop() || s < 0 || s >= (int) result.insts.size()) return;
    // golpe mas claro de este instrumento: fuerte y con espacio hasta el siguiente ataque
    double bestScore = -1, bestT = -1;
    for (auto& h : result.hits)
    {
        if (h.inst != s) continue;
        double gap = 0.7;
        for (double o : result.onsets) if (o > h.time + 0.01) { gap = std::min (gap, o - h.time); break; }
        int together = 0;
        for (auto& g : result.hits) if (std::abs (g.time - h.time) < 0.01) ++together;
        const double score = h.rel * std::min (gap, 0.4) / together;
        if (score > bestScore) { bestScore = score; bestT = h.time; }
    }
    if (bestT < 0) return;
    double end = bestT + 0.7;
    for (double o : result.onsets) if (o > bestT + 0.01) { end = std::min (end, o - 0.004); break; }
    end = std::max (end, bestT + 0.06);
    const int a = (int) (bestT * loopRate), n = std::min (loop.getNumSamples() - a, (int) ((end - bestT) * loopRate));
    if (n <= 0) return;
    juce::AudioBuffer<float> b (loop.getNumChannels(), n);
    for (int ch = 0; ch < loop.getNumChannels(); ++ch) b.copyFrom (ch, 0, loop, ch, a, n);
    const int f = std::min (n / 4, (int) (0.005 * loopRate));
    b.applyGainRamp (n - f, f, 1.0f, 0.0f);
    setAudition (b, loopRate);
}

void ReDrumProcessor::auditionSample (int s)
{
    if (s < 0 || s >= (int) result.insts.size() || result.insts[(size_t) s].adapted.empty()) return;
    const auto& m = result.insts[(size_t) s].adapted.rbegin()->second.front();
    juce::AudioBuffer<float> b (1, (int) m.size());
    for (size_t i = 0; i < m.size(); ++i) b.setSample (0, (int) i, m[i] * result.insts[(size_t) s].volume);
    setAudition (b, loopRate);
}

void ReDrumProcessor::auditionMissing()
{
    if (! hasLoop() || result.missing.empty()) return;
    juce::AudioBuffer<float> out (loop.getNumChannels(), 0);
    std::vector<juce::AudioBuffer<float>> parts;
    int total = 0;
    for (auto& m : result.missing)
    {
        double end = m.time + 0.5;
        for (double o : result.onsets) if (o > m.time + 0.01) { end = std::min (end, o - 0.004); break; }
        const int a = (int) (m.time * loopRate), n = std::min (loop.getNumSamples() - a, (int) ((end - m.time) * loopRate));
        if (n <= 0) continue;
        juce::AudioBuffer<float> b (loop.getNumChannels(), n + (int) (0.35 * loopRate));
        b.clear();
        for (int ch = 0; ch < loop.getNumChannels(); ++ch) b.copyFrom (ch, 0, loop, ch, a, n);
        const int f = std::min (n / 4, (int) (0.005 * loopRate));
        b.applyGainRamp (n - f, f, 1.0f, 0.0f);
        total += b.getNumSamples();
        parts.push_back (std::move (b));
    }
    out.setSize (loop.getNumChannels(), total);
    int pos = 0;
    for (auto& b : parts)
    {
        for (int ch = 0; ch < out.getNumChannels(); ++ch) out.copyFrom (ch, pos, b, ch, 0, b.getNumSamples());
        pos += b.getNumSamples();
    }
    if (total > 0) setAudition (out, loopRate);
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

// ---- exportar ----
bool ReDrumProcessor::exportWav (const juce::File& file)
{
    if (! hasRendered()) return false;
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (file), loopRate,
                                                                     (unsigned int) rendered.getNumChannels(), 24, {}, 0));
    if (w == nullptr) return false;
    return w->writeFromAudioSampleBuffer (rendered, 0, rendered.getNumSamples());
}

bool ReDrumProcessor::exportMidi (const juce::File& file, double bpm)
{
    if (result.hits.empty()) return false;
    bpm = juce::jlimit (20.0, 400.0, bpm);
    constexpr int ppq = 960;
    juce::MidiMessageSequence seq;
    seq.addEvent (juce::MidiMessage::tempoMetaEvent ((int) std::lround (60000000.0 / bpm)), 0);
    seq.addEvent (juce::MidiMessage::timeSignatureMetaEvent (4, 4), 0);
    // nota General MIDI de cada instrumento segun su sample; repetidas usan la siguiente libre
    std::vector<int> notes (slots.size());
    std::set<int> taken;
    for (size_t i = 0; i < slots.size(); ++i)
    {
        const auto& sn = slots[i].sampleName;
        int n = 65;
        if (slots[i].category == "kick" || sn.containsIgnoreCase ("kick")) n = 36;
        else if (sn.containsIgnoreCase ("guiro")) n = 73;
        else if (sn.containsIgnoreCase ("bongoh")) n = 60;
        else if (sn.containsIgnoreCase ("bongo")) n = 61;
        else if (sn.containsIgnoreCase ("quinto")) n = 62;
        else if (sn.containsIgnoreCase ("tumba")) n = 64;
        else if (sn.containsIgnoreCase ("conga")) n = 63;
        while (taken.count (n) > 0) ++n;
        taken.insert (n);
        notes[i] = n;
        seq.addEvent (juce::MidiMessage::textMetaEvent (3, slots[i].label + " = " + juce::MidiMessage::getMidiNoteName (n, true, true, 3)), 0);
    }
    for (auto& h : result.hits)
    {
        if (h.inst < 0 || h.inst >= (int) notes.size()) continue;
        const double ticks = h.time * bpm / 60.0 * ppq;
        const auto vel = (juce::uint8) juce::jlimit (1, 127, (int) std::lround ((settings.dynamics ? h.rel : 1.0f) * 127.0f));
        seq.addEvent (juce::MidiMessage::noteOn (10, notes[(size_t) h.inst], vel), ticks);
        seq.addEvent (juce::MidiMessage::noteOff (10, notes[(size_t) h.inst]), ticks + ppq / 4.0);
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
// Estado: se guarda con el proyecto del DAW (rutas, ajustes, volumenes y golpes editados).
void ReDrumProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    juce::ValueTree state ("REDRUM");
    state.setProperty ("version", 2, nullptr);
    state.appendChild (apvts.copyState(), nullptr);
    state.setProperty ("loop", loopFile.getFullPathName(), nullptr);
    state.setProperty ("library", includeLibrary, nullptr);
    state.setProperty ("sensitivity", settings.sensitivity, nullptr);
    state.setProperty ("dynamics", settings.dynamics, nullptr);
    state.setProperty ("choke", settings.choke, nullptr);
    juce::ValueTree files ("SAMPLES");
    for (auto& f : sampleFiles)
    {
        juce::ValueTree s ("FILE");
        s.setProperty ("path", f.getFullPathName(), nullptr);
        files.appendChild (s, nullptr);
    }
    state.appendChild (files, nullptr);
    juce::ValueTree vols ("VOLUMES");
    for (auto& in : result.insts)
    {
        juce::ValueTree v ("V");
        v.setProperty ("name", in.name, nullptr);
        v.setProperty ("volume", in.volume, nullptr);
        vols.appendChild (v, nullptr);
    }
    state.appendChild (vols, nullptr);
    juce::String hits;
    for (auto& h : result.hits)
        if (h.inst >= 0 && h.inst < (int) result.insts.size())
            hits << juce::String (h.time, 5) << "|" << result.insts[(size_t) h.inst].name << "|" << juce::String (h.rel, 3) << ";";
    state.setProperty ("hits", hits, nullptr);
    if (auto xml = state.createXml()) copyXmlToBinary (*xml, destData);
}

void ReDrumProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);
    if (xml == nullptr) return;
    auto state = juce::ValueTree::fromXml (*xml);
    if (! state.hasType ("REDRUM")) return;
    if (auto p = state.getChildWithName (apvts.state.getType()); p.isValid()) apvts.replaceState (p);
    includeLibrary = (bool) state.getProperty ("library", true);
    settings.sensitivity = (float) state.getProperty ("sensitivity", 0.5f);
    settings.dynamics = (bool) state.getProperty ("dynamics", true);
    settings.choke = (bool) state.getProperty ("choke", true);
    sampleFiles.clear();
    for (auto f : state.getChildWithName ("SAMPLES"))
    {
        juce::File file (f.getProperty ("path").toString());
        if (file.existsAsFile()) sampleFiles.add (file);
    }
    savedVolumes.clear();
    for (auto v : state.getChildWithName ("VOLUMES"))
        savedVolumes[v.getProperty ("name").toString()] = (float) v.getProperty ("volume", 1.0f);
    pendingHitsState = state.getProperty ("hits").toString();
    juce::File lf (state.getProperty ("loop").toString());
    juce::String err;
    if (lf.getFullPathName().isNotEmpty() && lf.existsAsFile()) loadLoop (lf, err);
    else sendChangeMessage();
}

juce::AudioProcessorEditor* ReDrumProcessor::createEditor() { return new ReDrumEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ReDrumProcessor(); }

#include "PluginEditor.h"

namespace
{
juce::String tr (const char* utf8) { return juce::String::fromUTF8 (utf8); }

const juce::Colour bg       { 0xff15171c };
const juce::Colour panel    { 0xff1e2128 };
const juce::Colour panel2   { 0xff262a33 };
const juce::Colour textCol  { 0xffe8eaef };
const juce::Colour dimText  { 0xff9097a6 };
const juce::Colour accent   { 0xffff7a3d };

juce::String audioWildcard() { return "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3"; }
}

namespace ui
{
juce::Colour slotColour (int i)
{
    static const juce::Colour pal[] = {
        juce::Colour (0xffff5a5f), juce::Colour (0xffffb347), juce::Colour (0xfff7e05e), juce::Colour (0xff5ee07a),
        juce::Colour (0xff4ed4d4), juce::Colour (0xff5b9dff), juce::Colour (0xffa77bff), juce::Colour (0xffff7ad9),
        juce::Colour (0xffc0d86b), juce::Colour (0xffff9a76), juce::Colour (0xff7fd1ff), juce::Colour (0xffd9a7ff) };
    return pal[(size_t) ((i % 12) + 12) % 12];
}

// ---------------------------------------------------------------------------
WaveformView::WaveformView (ReDrumProcessor& p) : proc (p)
{
    startTimerHz (30);
}

void WaveformView::computePeaks (const juce::AudioBuffer<float>& b, std::vector<std::pair<float, float>>& out, int width)
{
    out.clear();
    const int n = b.getNumSamples();
    if (n == 0 || width <= 0) return;
    out.resize ((size_t) width);
    for (int x = 0; x < width; ++x)
    {
        const int s0 = (int) ((juce::int64) x * n / width), s1 = std::max (s0 + 1, (int) ((juce::int64) (x + 1) * n / width));
        float lo = 0, hi = 0;
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
        {
            auto r = juce::FloatVectorOperations::findMinAndMax (b.getReadPointer (ch, s0), std::min (s1, n) - s0);
            lo = std::min (lo, r.getStart()); hi = std::max (hi, r.getEnd());
        }
        out[(size_t) x] = { lo, hi };
    }
}

void WaveformView::refresh()
{
    auto r = getLocalBounds().toFloat().reduced (1);
    laneOrig = r.removeFromTop (r.getHeight() * 0.58f);
    r.removeFromTop (4);
    laneNew = r;
    const int w = (int) laneOrig.getWidth();
    computePeaks (proc.getLoop(), peaksOrig, w);
    if (proc.hasRendered()) computePeaks (proc.getRendered(), peaksNew, w); else peaksNew.clear();

    // golpes en la misma posicion se apilan
    const auto& hits = proc.getAnalysis().hits;
    stackIndex.assign (hits.size(), 0);
    for (size_t i = 1; i < hits.size(); ++i)
        if (hits[i].position == hits[i - 1].position) stackIndex[i] = stackIndex[i - 1] + 1;
    repaint();
}

juce::Point<float> WaveformView::markerPos (int h) const
{
    const auto& a = proc.getAnalysis();
    const float x = laneOrig.getX() + (float) ((double) a.hits[(size_t) h].position / (double) std::max<juce::int64> (1, a.length) * laneOrig.getWidth());
    return { x, laneOrig.getY() + 9.0f + 12.0f * (float) stackIndex[(size_t) h] };
}

int WaveformView::hitAt (juce::Point<float> p) const
{
    const auto& hits = proc.getAnalysis().hits;
    int best = -1; float bestD = 8.0f;
    for (int i = 0; i < (int) hits.size() && i < (int) stackIndex.size(); ++i)
    {
        const auto m = markerPos (i);
        const float d = m.getDistanceFrom (p);
        if (d < bestD) { bestD = d; best = i; }
    }
    if (best >= 0) return best;
    // cerca de la linea del golpe (solo si hay uno en esa posicion)
    for (int i = 0; i < (int) hits.size() && i < (int) stackIndex.size(); ++i)
        if (std::abs (markerPos (i).x - p.x) < 3.0f && laneOrig.contains (p) && stackIndex[(size_t) i] == 0
            && (i + 1 >= (int) hits.size() || hits[(size_t) i + 1].position != hits[(size_t) i].position))
            return i;
    return -1;
}

void WaveformView::paint (juce::Graphics& g)
{
    g.setColour (panel);
    g.fillRoundedRectangle (laneOrig, 6.0f);
    g.fillRoundedRectangle (laneNew, 6.0f);

    auto drawPeaks = [&] (const std::vector<std::pair<float, float>>& peaks, juce::Rectangle<float> lane, juce::Colour c)
    {
        if (peaks.empty()) return;
        const float mid = lane.getCentreY(), half = lane.getHeight() * 0.45f;
        g.setColour (c);
        for (size_t x = 0; x < peaks.size(); ++x)
        {
            const float y0 = mid - peaks[x].second * half, y1 = mid - peaks[x].first * half;
            g.drawVerticalLine ((int) (lane.getX() + (float) x), y0, std::max (y1, y0 + 1.0f));
        }
    };

    g.setFont (juce::FontOptions (12.0f));
    if (! proc.hasLoop())
    {
        g.setColour (dimText);
        g.setFont (juce::FontOptions (17.0f));
        g.drawFittedText (tr ("Arrastra aquí tu loop de percusión (WAV, MP3, FLAC, AIFF, OGG)\no usa el botón \"Cargar loop\""),
                          laneOrig.toNearestInt(), juce::Justification::centred, 2);
        return;
    }

    drawPeaks (peaksOrig, laneOrig, juce::Colour (0xff59606e));
    drawPeaks (peaksNew, laneNew, accent.withAlpha (0.85f));

    g.setColour (dimText);
    g.drawText ("ORIGINAL", laneOrig.reduced (8, 4).toNearestInt(), juce::Justification::bottomLeft);
    g.drawText (proc.hasRendered() ? "NUEVO (con tus samples)" : tr ("NUEVO: carga tus samples en las casillas de abajo"),
                laneNew.reduced (8, 4).toNearestInt(), juce::Justification::bottomLeft);

    const auto& a = proc.getAnalysis();
    for (int i = 0; i < (int) a.hits.size() && i < (int) stackIndex.size(); ++i)
    {
        const auto m = markerPos (i);
        const auto c = slotColour (a.hits[(size_t) i].sound);
        if (stackIndex[(size_t) i] == 0)
        {
            g.setColour (c.withAlpha (0.35f));
            g.drawVerticalLine ((int) m.x, laneOrig.getY() + 4, laneOrig.getBottom());
            g.drawVerticalLine ((int) m.x, laneNew.getY(), laneNew.getBottom());
        }
        const float r = (i == hovered) ? 6.0f : 4.5f;
        g.setColour (c.withAlpha (0.4f + 0.6f * a.hits[(size_t) i].gain));
        g.fillEllipse (m.x - r, m.y - r, 2 * r, 2 * r);
        if (i == hovered) { g.setColour (juce::Colours::white); g.drawEllipse (m.x - r, m.y - r, 2 * r, 2 * r, 1.2f); }
    }

    if (hovered >= 0 && hovered < (int) a.hits.size())
    {
        const auto& h = a.hits[(size_t) hovered];
        const auto m = markerPos (hovered);
        juce::String txt = proc.slots[(size_t) h.sound].label + "  " + juce::String ((double) h.position / a.sampleRate, 3) + " s  "
                           + tr ("fuerza ") + juce::String (juce::roundToInt (h.gain * 100)) + "%";
        auto box = juce::Rectangle<float> (0, 0, 230, 20).withPosition (juce::jlimit (laneOrig.getX(), laneOrig.getRight() - 230, m.x + 8), m.y + 6);
        g.setColour (juce::Colours::black.withAlpha (0.8f));
        g.fillRoundedRectangle (box, 4);
        g.setColour (textCol);
        g.drawText (txt, box.reduced (6, 0), juce::Justification::centredLeft);
    }

    // cabezal de reproduccion
    const double len = (double) a.length / a.sampleRate;
    if (len > 0 && lastPlayPos >= 0)
    {
        const float x = laneOrig.getX() + (float) (lastPlayPos / len) * laneOrig.getWidth();
        g.setColour (juce::Colours::white.withAlpha (0.8f));
        g.drawVerticalLine ((int) x, laneOrig.getY(), laneNew.getBottom());
    }
}

void WaveformView::timerCallback()
{
    const double pos = proc.isPlaying() || proc.getPlayPositionSeconds() > 0 ? proc.getPlayPositionSeconds() : -1;
    if (std::abs (pos - lastPlayPos) > 1e-4) { lastPlayPos = pos; repaint(); }
}

void WaveformView::mouseMove (const juce::MouseEvent& e)
{
    const int h = hitAt (e.position);
    if (h != hovered) { hovered = h; repaint(); }
}

void WaveformView::mouseDown (const juce::MouseEvent& e)
{
    auto& a = proc.getAnalysis();
    if (a.sounds.empty()) return;
    const int h = hitAt (e.position);
    juce::PopupMenu menu, change;
    juce::Component::SafePointer<WaveformView> safe (this);

    if (h >= 0)
    {
        const auto& hit = a.hits[(size_t) h];
        menu.addSectionHeader ("Golpe en " + juce::String ((double) hit.position / a.sampleRate, 3) + " s");
        for (int s = 0; s < (int) proc.slots.size(); ++s)
            change.addItem (100 + s, proc.slots[(size_t) s].label, true, s == hit.sound);
        menu.addSubMenu ("Cambiar a", change);
        menu.addItem (1, "Eliminar golpe");
        menu.addItem (2, tr ("Escuchar este sonido (original)"));
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea ({ e.getScreenX(), e.getScreenY(), 1, 1 }),
                            [safe, h, &p = proc, sound = hit.sound] (int r)
                            {
                                if (safe == nullptr) return;
                                if (r == 1) p.removeHit (h);
                                else if (r == 2) p.auditionOriginal (sound);
                                else if (r >= 100) p.setHitSound (h, r - 100);
                            });
    }
    else if (laneOrig.contains (e.position) || laneNew.contains (e.position))
    {
        const auto pos = (juce::int64) ((e.position.x - laneOrig.getX()) / laneOrig.getWidth() * (double) a.length);
        menu.addSectionHeader (tr ("Agregar golpe en ") + juce::String ((double) pos / a.sampleRate, 3) + " s");
        for (int s = 0; s < (int) proc.slots.size(); ++s)
            menu.addItem (100 + s, proc.slots[(size_t) s].label);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea ({ e.getScreenX(), e.getScreenY(), 1, 1 }),
                            [safe, pos, &p = proc] (int r)
                            {
                                if (safe != nullptr && r >= 100) p.addHit (pos, r - 100);
                            });
    }
}

// ---------------------------------------------------------------------------
SlotRow::SlotRow (ReDrumProcessor& p, int i, std::function<void (const juce::String&)> onMessage)
    : proc (p), index (i), message (std::move (onMessage))
{
    name.setEditableText (true);
    name.addItemList (redrum::categoryNames(), 1);
    name.onChange = [this]
    {
        auto t = name.getText().trim();
        if (t.isNotEmpty() && t != proc.slots[(size_t) index].label) proc.setSlotLabel (index, t);
    };
    addAndMakeVisible (name);

    count.setColour (juce::Label::textColourId, dimText);
    count.setJustificationType (juce::Justification::centred);
    addAndMakeVisible (count);

    playOrig.setButtonText (tr ("Oír original"));
    playOrig.setTooltip ("Escucha un golpe de este sonido tal como suena en el loop");
    playOrig.onClick = [this] { proc.auditionOriginal (index); };
    addAndMakeVisible (playOrig);

    sampleButton.onClick = [this] { chooseFile(); };
    sampleButton.setTooltip ("Haz clic para elegir tu sample o arrastralo aqui");
    addAndMakeVisible (sampleButton);

    playMine.setButtonText (tr ("Oír tuyo"));
    playMine.onClick = [this] { proc.auditionSample (index); };
    addAndMakeVisible (playMine);

    clear.setButtonText ("X");
    clear.setTooltip ("Quitar el sample de esta casilla");
    clear.onClick = [this] { proc.clearSlotSample (index); };
    addAndMakeVisible (clear);

    volume.setSliderStyle (juce::Slider::LinearHorizontal);
    volume.setTextBoxStyle (juce::Slider::TextBoxRight, false, 52, 18);
    volume.setRange (-24.0, 12.0, 0.1);
    volume.setTextValueSuffix (" dB");
    volume.setDoubleClickReturnValue (true, 0.0);
    volume.onDragEnd = [this] { proc.setSlotVolume (index, juce::Decibels::decibelsToGain ((float) volume.getValue(), -60.0f)); };
    volume.onValueChange = [this] { if (! volume.isMouseButtonDown()) proc.setSlotVolume (index, juce::Decibels::decibelsToGain ((float) volume.getValue(), -60.0f)); };
    addAndMakeVisible (volume);
    refresh();
}

void SlotRow::refresh()
{
    if (index >= (int) proc.slots.size()) return;
    const auto& s = proc.slots[(size_t) index];
    name.setText (s.label, juce::dontSendNotification);
    const int n = index < (int) proc.getAnalysis().sounds.size() ? proc.getAnalysis().sounds[(size_t) index].count : 0;
    count.setText (juce::String (n) + (n == 1 ? " golpe" : " golpes"), juce::dontSendNotification);
    sampleButton.setButtonText (s.hasSample() ? s.file.getFileName() : tr ("+ Arrastra tu sample aquí o haz clic"));
    sampleButton.setColour (juce::TextButton::buttonColourId, s.hasSample() ? slotColour (index).withAlpha (0.35f) : panel2);
    playMine.setEnabled (s.hasSample());
    clear.setEnabled (s.hasSample());
    volume.setValue (juce::Decibels::gainToDecibels (s.volume, -24.0f), juce::dontSendNotification);
    repaint();
}

void SlotRow::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (2, 3);
    g.setColour (dragOver ? panel2.brighter (0.15f) : panel);
    g.fillRoundedRectangle (r, 6);
    g.setColour (slotColour (index));
    g.fillRoundedRectangle (r.removeFromLeft (8), 3);
    if (dragOver)
    {
        g.setColour (slotColour (index));
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (2, 3), 6, 2);
    }
}

void SlotRow::resized()
{
    auto r = getLocalBounds().reduced (16, 10);
    name.setBounds (r.removeFromLeft (170));
    r.removeFromLeft (6);
    count.setBounds (r.removeFromLeft (80));
    r.removeFromLeft (6);
    playOrig.setBounds (r.removeFromLeft (92));
    r.removeFromLeft (10);
    clear.setBounds (r.removeFromRight (30));
    r.removeFromRight (6);
    volume.setBounds (r.removeFromRight (170));
    r.removeFromRight (8);
    playMine.setBounds (r.removeFromRight (82));
    r.removeFromRight (6);
    sampleButton.setBounds (r);
}

void SlotRow::filesDropped (const juce::StringArray& files, int, int)
{
    dragOver = false;
    repaint();
    if (files.isEmpty()) return;
    juce::String err;
    if (! proc.loadSlotSample (index, juce::File (files[0]), err)) message (err);
}

void SlotRow::chooseFile()
{
    chooser = std::make_unique<juce::FileChooser> ("Elige tu sample para " + proc.slots[(size_t) index].label,
                                                   proc.slots[(size_t) index].file.existsAsFile() ? proc.slots[(size_t) index].file
                                                                                                  : juce::File(),
                                                   audioWildcard());
    juce::Component::SafePointer<SlotRow> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [safe] (const juce::FileChooser& fc)
                          {
                              if (safe == nullptr || fc.getResult() == juce::File()) return;
                              juce::String err;
                              if (! safe->proc.loadSlotSample (safe->index, fc.getResult(), err)) safe->message (err);
                          });
}

// ---------------------------------------------------------------------------
DragOutButton::DragOutButton (const juce::String& buttonText, std::function<juce::File()> makeFile)
    : juce::TextButton (buttonText), make (std::move (makeFile))
{
    setTooltip ("Arrastra este boton a una pista de tu DAW");
}

void DragOutButton::mouseDrag (const juce::MouseEvent& e)
{
    if (dragging || e.getDistanceFromDragStart() < 6) return;
    auto f = make();
    if (! f.existsAsFile()) return;
    dragging = true;
    juce::Component::SafePointer<DragOutButton> safe (this);
    juce::DragAndDropContainer::performExternalDragDropOfFiles ({ f.getFullPathName() }, false, this,
                                                                [safe] { if (safe != nullptr) safe->dragging = false; });
}
} // namespace ui

// ===========================================================================
ReDrumEditor::ReDrumEditor (ReDrumProcessor& p)
    : AudioProcessorEditor (&p), proc (p), waveform (p),
      dragWav (tr ("Arrastrar WAV"), [this] { return proc.writeTempWav(); }),
      dragMidi (tr ("Arrastrar MIDI"), [this] { return proc.writeTempMidi (currentBpm()); })
{
    laf.setColourScheme ({ bg, panel, panel, panel2, textCol, accent, juce::Colours::white, panel2, textCol });
    laf.setColour (juce::TextButton::buttonColourId, panel2);
    laf.setColour (juce::TextButton::buttonOnColourId, accent);
    laf.setColour (juce::ComboBox::backgroundColourId, panel2);
    laf.setColour (juce::Slider::thumbColourId, accent);
    laf.setColour (juce::Slider::trackColourId, accent.withAlpha (0.6f));
    laf.setColour (juce::Slider::backgroundColourId, panel2);
    laf.setColour (juce::ToggleButton::tickColourId, accent);
    setLookAndFeel (&laf);

    loadLoopButton.setButtonText ("Cargar loop");
    loadLoopButton.onClick = [this] { chooseLoop(); };
    addAndMakeVisible (loadLoopButton);

    loopName.setColour (juce::Label::textColourId, dimText);
    addAndMakeVisible (loopName);

    auto setupSlider = [this] (juce::Slider& s, juce::Label& l, const juce::String& text, const juce::String& tip)
    {
        s.setSliderStyle (juce::Slider::LinearHorizontal);
        s.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        s.setRange (0.0, 1.0, 0.01);
        s.setTooltip (tip);
        addAndMakeVisible (s);
        l.setText (text, juce::dontSendNotification);
        l.setColour (juce::Label::textColourId, dimText);
        l.setFont (juce::FontOptions (12.0f));
        addAndMakeVisible (l);
    };
    setupSlider (sensitivity, sensLabel, tr ("Sensibilidad de golpes"), tr ("Más alto = detecta también los golpes más suaves"));
    setupSlider (separation, sepLabel, tr ("Separación de sonidos"), tr ("Más alto = separa en más sonidos distintos. Más bajo = junta sonidos parecidos"));
    sensitivity.setValue (proc.settings.sensitivity, juce::dontSendNotification);
    separation.setValue (proc.settings.separation, juce::dontSendNotification);
    sensitivity.onValueChange = [this] { proc.settings.sensitivity = (float) sensitivity.getValue(); };
    separation.onValueChange = [this] { proc.settings.separation = (float) separation.getValue(); };
    sensitivity.onDragEnd = [this] { proc.startAnalysis(); };
    separation.onDragEnd = [this] { proc.startAnalysis(); };

    splitToggle.setButtonText ("Golpes dobles");
    splitToggle.setTooltip ("Detecta cuando suenan dos sonidos a la vez (por ejemplo kick + hi-hat)");
    splitToggle.setToggleState (proc.settings.splitSimultaneous, juce::dontSendNotification);
    splitToggle.onClick = [this] { proc.settings.splitSimultaneous = splitToggle.getToggleState(); proc.startAnalysis(); };
    addAndMakeVisible (splitToggle);

    stemsToggle.setButtonText ("Separar stems");
    stemsToggle.setTooltip (tr ("Separa el loop en Kick, Snare, Hi-hats, Percusión y Resto (bajo, melodía) antes de analizar. "
                                "Así cada golpe se reconoce sin lo que suena encima."));
    stemsToggle.setToggleState (proc.settings.separateStems, juce::dontSendNotification);
    stemsToggle.onClick = [this]
    {
        proc.settings.separateStems = stemsToggle.getToggleState();
        splitToggle.setEnabled (! proc.settings.separateStems);
        proc.startAnalysis();
    };
    addAndMakeVisible (stemsToggle);
    splitToggle.setEnabled (! proc.settings.separateStems);

    stemsLabel.setText (tr ("Oír stems:"), juce::dontSendNotification);
    stemsLabel.setColour (juce::Label::textColourId, dimText);
    addAndMakeVisible (stemsLabel);
    const char* stemShort[] = { "Kick", "Snare / Clap", "Hi-Hats", "", "Resto" };
    for (int i = 0; i < redrum::numStems; ++i)
    {
        stemButtons[i].setButtonText (i == redrum::stemPerc ? tr ("Percusión") : juce::String (stemShort[i]));
        stemButtons[i].setTooltip (tr ("Escucha el stem \"") + redrum::stemName (i) + tr ("\" (clic otra vez para detener)"));
        stemButtons[i].setClickingTogglesState (false);
        stemButtons[i].onClick = [this, i] { proc.auditionStem (i); updateStemButtons(); };
        addAndMakeVisible (stemButtons[i]);
    }
    exportStemsButton.setButtonText ("Exportar stems");
    exportStemsButton.setTooltip ("Guarda los 5 stems como archivos WAV en una carpeta");
    exportStemsButton.onClick = [this]
    {
        chooser = std::make_unique<juce::FileChooser> ("Elige la carpeta para los stems", proc.getLoopFile().getParentDirectory());
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                              [this] (const juce::FileChooser& fc)
                              {
                                  auto f = fc.getResult();
                                  if (f == juce::File()) return;
                                  showMessage (proc.exportStems (f) ? "Stems guardados en " + f.getFullPathName() : "No se pudieron guardar los stems");
                              });
    };
    addAndMakeVisible (exportStemsButton);

    analyseButton.setButtonText ("Analizar de nuevo");
    analyseButton.onClick = [this] { proc.startAnalysis(); };
    addAndMakeVisible (analyseButton);

    status.setFont (juce::FontOptions (18.0f, juce::Font::bold));
    status.setColour (juce::Label::textColourId, textCol);
    addAndMakeVisible (status);

    addAndMakeVisible (waveform);
    hint.setText (tr ("Clic en un punto de color: cambiar o borrar ese golpe.  Clic en un espacio vacío: agregar un golpe."),
                  juce::dontSendNotification);
    hint.setFont (juce::FontOptions (12.0f));
    hint.setColour (juce::Label::textColourId, dimText);
    addAndMakeVisible (hint);

    slotViewport.setViewedComponent (&slotContainer, false);
    slotViewport.setScrollBarsShown (true, false);
    addAndMakeVisible (slotViewport);

    playButton.setClickingTogglesState (false);
    playButton.onClick = [this] { proc.setPlaying (! proc.isPlaying()); playButton.setButtonText (proc.isPlaying() ? "Detener" : "Reproducir"); };
    playButton.setButtonText ("Reproducir");
    addAndMakeVisible (playButton);

    monitorOrig.setButtonText ("Original");
    monitorNew.setButtonText ("Nuevo");
    for (auto* b : { &monitorOrig, &monitorNew })
    {
        b->setClickingTogglesState (false);
        addAndMakeVisible (b);
    }
    monitorOrig.setConnectedEdges (juce::Button::ConnectedOnRight);
    monitorNew.setConnectedEdges (juce::Button::ConnectedOnLeft);
    monitorOrig.onClick = [this] { proc.apvts.getParameter ("monitor")->setValueNotifyingHost (0.0f); updateMonitorButtons(); };
    monitorNew.onClick = [this] { proc.apvts.getParameter ("monitor")->setValueNotifyingHost (1.0f); updateMonitorButtons(); };

    followToggle.setButtonText ("Seguir al DAW");
    followToggle.setTooltip ("Cuando el DAW reproduce, el loop suena sincronizado con la linea de tiempo");
    addAndMakeVisible (followToggle);
    followAttach = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "follow", followToggle);

    dynamicsToggle.setButtonText (tr ("Dinámica"));
    dynamicsToggle.setTooltip ("Respeta la fuerza de cada golpe del original");
    dynamicsToggle.setToggleState (proc.useDynamics, juce::dontSendNotification);
    dynamicsToggle.onClick = [this] { proc.useDynamics = dynamicsToggle.getToggleState(); proc.rerender(); };
    addAndMakeVisible (dynamicsToggle);

    wrapToggle.setButtonText ("Colas al inicio");
    wrapToggle.setTooltip ("Las colas que pasan del final del loop suenan al principio (para que el loop se repita sin cortes)");
    wrapToggle.setToggleState (proc.wrapTails, juce::dontSendNotification);
    wrapToggle.onClick = [this] { proc.wrapTails = wrapToggle.getToggleState(); proc.rerender(); };
    addAndMakeVisible (wrapToggle);

    level.setSliderStyle (juce::Slider::LinearHorizontal);
    level.setTextBoxStyle (juce::Slider::TextBoxRight, false, 64, 18);
    level.setTextValueSuffix (" dB");
    addAndMakeVisible (level);
    levelAttach = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, "level", level);
    levelLabel.setText ("Volumen", juce::dontSendNotification);
    levelLabel.setColour (juce::Label::textColourId, dimText);
    addAndMakeVisible (levelLabel);

    bpmLabel.setText ("BPM (MIDI)", juce::dontSendNotification);
    bpmLabel.setColour (juce::Label::textColourId, dimText);
    addAndMakeVisible (bpmLabel);
    bpmValue.setEditable (true);
    bpmValue.setColour (juce::Label::backgroundColourId, panel2);
    bpmValue.setJustificationType (juce::Justification::centred);
    bpmValue.setText (juce::String (proc.suggestedBpm(), 2), juce::dontSendNotification);
    addAndMakeVisible (bpmValue);

    exportWavButton.setButtonText ("Exportar WAV");
    exportWavButton.onClick = [this]
    {
        if (! proc.hasRendered()) { showMessage ("Primero carga al menos un sample en una casilla"); return; }
        auto def = proc.getLoopFile().getSiblingFile (proc.getLoopFile().getFileNameWithoutExtension() + "_ReDrum.wav");
        chooser = std::make_unique<juce::FileChooser> ("Guardar loop nuevo", def, "*.wav");
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                              [this] (const juce::FileChooser& fc)
                              {
                                  auto f = fc.getResult();
                                  if (f == juce::File()) return;
                                  f = f.withFileExtension ("wav");
                                  showMessage (proc.exportWav (f) ? "Guardado: " + f.getFileName() : "No se pudo guardar el WAV");
                              });
    };
    addAndMakeVisible (exportWavButton);

    exportMidiButton.setButtonText ("Exportar MIDI");
    exportMidiButton.onClick = [this]
    {
        if (proc.getAnalysis().hits.empty()) { showMessage ("Primero carga y analiza un loop"); return; }
        auto def = proc.getLoopFile().getSiblingFile (proc.getLoopFile().getFileNameWithoutExtension() + "_ReDrum.mid");
        chooser = std::make_unique<juce::FileChooser> ("Guardar MIDI", def, "*.mid");
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                              [this] (const juce::FileChooser& fc)
                              {
                                  auto f = fc.getResult();
                                  if (f == juce::File()) return;
                                  f = f.withFileExtension ("mid");
                                  showMessage (proc.exportMidi (f, currentBpm()) ? "Guardado: " + f.getFileName() : "No se pudo guardar el MIDI");
                              });
    };
    addAndMakeVisible (exportMidiButton);
    addAndMakeVisible (dragWav);
    addAndMakeVisible (dragMidi);

    proc.addChangeListener (this);
    setResizable (true, true);
    setResizeLimits (900, 600, 1800, 1400);
    setSize (1040, 720);
    refreshAll();
    startTimerHz (8);
}

ReDrumEditor::~ReDrumEditor()
{
    proc.removeChangeListener (this);
    setLookAndFeel (nullptr);
}

double ReDrumEditor::currentBpm() const
{
    const double v = bpmValue.getText().getDoubleValue();
    return v > 20 ? v : proc.suggestedBpm();
}

void ReDrumEditor::showMessage (const juce::String& text)
{
    transientMessage = text;
    messageTime = juce::Time::getMillisecondCounter();
    refreshAll();
}

void ReDrumEditor::updateMonitorButtons()
{
    const bool isNew = proc.apvts.getRawParameterValue ("monitor")->load() > 0.5f;
    monitorOrig.setToggleState (! isNew, juce::dontSendNotification);
    monitorNew.setToggleState (isNew, juce::dontSendNotification);
}

void ReDrumEditor::rebuildSlots()
{
    rows.clear();
    slotContainer.removeAllChildren();
    for (int i = 0; i < (int) proc.slots.size(); ++i)
    {
        rows.push_back (std::make_unique<ui::SlotRow> (proc, i, [this] (const juce::String& m) { showMessage (m); }));
        slotContainer.addAndMakeVisible (*rows.back());
    }
    resized();
}

void ReDrumEditor::refreshAll()
{
    if (rows.size() != proc.slots.size()) rebuildSlots();
    for (auto& r : rows) r->refresh();

    loopName.setText (proc.hasLoop() ? proc.getLoopFile().getFileName() + "   (" + juce::String (proc.getLoop().getNumSamples() / proc.getLoopRate(), 2) + " s)"
                                     : juce::String ("Sin loop cargado"),
                      juce::dontSendNotification);

    juce::String st;
    const auto& a = proc.getAnalysis();
    if (transientMessage.isNotEmpty() && juce::Time::getMillisecondCounter() - messageTime < 6000)
        st = transientMessage;
    else if (proc.isAnalysing())
        st = tr ("Analizando el loop") + juce::String::repeatedString (".", 1 + spinner % 3);
    else if (! proc.hasLoop())
        st = tr ("1. Carga tu loop de percusión de mala calidad");
    else if (a.sounds.empty())
        st = tr ("No se encontraron golpes. Sube la sensibilidad y vuelve a analizar.");
    else
    {
        int loaded = 0;
        for (auto& s : proc.slots) loaded += s.hasSample() ? 1 : 0;
        st = "Se detectaron " + juce::String ((int) a.sounds.size()) + (a.sounds.size() == 1 ? " sonido" : " sonidos distintos")
             + " en " + juce::String ((int) a.hits.size()) + " golpes";
        if (a.combinedHits > 0) st << " (" << a.combinedHits << " dobles)";
        st << "   |   " << tr ("Samples cargados: ") << loaded << " de " << (int) a.sounds.size();
    }
    status.setText (st, juce::dontSendNotification);

    analyseButton.setEnabled (proc.hasLoop() && ! proc.isAnalysing());
    const bool canExport = proc.hasRendered();
    exportWavButton.setEnabled (canExport);
    dragWav.setEnabled (canExport);
    exportMidiButton.setEnabled (! a.hits.empty());
    dragMidi.setEnabled (! a.hits.empty());
    playButton.setEnabled (proc.hasLoop());
    playButton.setButtonText (proc.isPlaying() ? "Detener" : "Reproducir");
    updateMonitorButtons();
    updateStemButtons();
    waveform.refresh();
}

void ReDrumEditor::updateStemButtons()
{
    const bool has = proc.hasStems();
    const int playingStem = proc.getAuditionStem();
    for (int i = 0; i < redrum::numStems; ++i)
    {
        stemButtons[i].setEnabled (has);
        stemButtons[i].setToggleState (playingStem == i, juce::dontSendNotification);
    }
    exportStemsButton.setEnabled (has);
}

void ReDrumEditor::changeListenerCallback (juce::ChangeBroadcaster*) { refreshAll(); }

void ReDrumEditor::timerCallback()
{
    if (proc.isAnalysing()) { ++spinner; refreshAll(); }
    else if (transientMessage.isNotEmpty() && juce::Time::getMillisecondCounter() - messageTime >= 6000)
    {
        transientMessage.clear();
        refreshAll();
    }
    updateMonitorButtons();
    updateStemButtons();
}

void ReDrumEditor::chooseLoop()
{
    chooser = std::make_unique<juce::FileChooser> ("Elige tu loop de percusion", proc.getLoopFile(), audioWildcard());
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
                          {
                              if (fc.getResult() == juce::File()) return;
                              juce::String err;
                              if (! proc.loadLoop (fc.getResult(), err)) showMessage (err);
                              else bpmValue.setText (juce::String (proc.suggestedBpm(), 2), juce::dontSendNotification);
                          });
}

void ReDrumEditor::filesDropped (const juce::StringArray& files, int, int)
{
    dragOver = false;
    repaint();
    if (files.isEmpty()) return;
    juce::String err;
    if (! proc.loadLoop (juce::File (files[0]), err)) showMessage (err);
    else bpmValue.setText (juce::String (proc.suggestedBpm(), 2), juce::dontSendNotification);
}

void ReDrumEditor::paint (juce::Graphics& g)
{
    g.fillAll (bg);
    auto top = getLocalBounds().removeFromTop (44).reduced (16, 0);
    g.setColour (accent);
    g.setFont (juce::FontOptions (24.0f, juce::Font::bold));
    g.drawText ("ReDrum", top.removeFromLeft (120), juce::Justification::centredLeft);
    g.setColour (dimText);
    g.setFont (juce::FontOptions (13.0f));
    g.drawText (tr ("Reconoce los sonidos de tu loop y lo rearma con tus samples"), top, juce::Justification::centredLeft);
}

void ReDrumEditor::paintOverChildren (juce::Graphics& g)
{
    if (dragOver)
    {
        g.setColour (accent.withAlpha (0.12f));
        g.fillRect (waveform.getBounds());
        g.setColour (accent);
        g.drawRect (waveform.getBounds(), 2);
    }
    if (proc.hasLoop() && proc.slots.empty() && ! proc.isAnalysing())
        return;
}

void ReDrumEditor::resized()
{
    auto r = getLocalBounds().reduced (16, 0);
    r.removeFromTop (44);

    auto row1 = r.removeFromTop (34);
    loadLoopButton.setBounds (row1.removeFromLeft (120));
    row1.removeFromLeft (10);
    analyseButton.setBounds (row1.removeFromRight (140));
    row1.removeFromRight (10);
    splitToggle.setBounds (row1.removeFromRight (124));
    stemsToggle.setBounds (row1.removeFromRight (124));
    row1.removeFromRight (6);
    {
        auto s = row1.removeFromRight (150);
        sepLabel.setBounds (s.removeFromTop (14));
        separation.setBounds (s);
    }
    row1.removeFromRight (10);
    {
        auto s = row1.removeFromRight (150);
        sensLabel.setBounds (s.removeFromTop (14));
        sensitivity.setBounds (s);
    }
    row1.removeFromRight (10);
    loopName.setBounds (row1);

    r.removeFromTop (8);
    status.setBounds (r.removeFromTop (28));
    r.removeFromTop (4);

    auto footer = r.removeFromBottom (90);
    {
        auto f1 = footer.removeFromTop (38).reduced (0, 4);
        playButton.setBounds (f1.removeFromLeft (110));
        f1.removeFromLeft (14);
        monitorOrig.setBounds (f1.removeFromLeft (80));
        monitorNew.setBounds (f1.removeFromLeft (80));
        f1.removeFromLeft (14);
        followToggle.setBounds (f1.removeFromLeft (130));
        dynamicsToggle.setBounds (f1.removeFromLeft (100));
        wrapToggle.setBounds (f1.removeFromLeft (130));
        f1.removeFromLeft (10);
        levelLabel.setBounds (f1.removeFromLeft (64));
        level.setBounds (f1.removeFromLeft (200));
        footer.removeFromTop (6);
        auto f2 = footer.removeFromTop (34).reduced (0, 3);
        bpmLabel.setBounds (f2.removeFromLeft (80));
        bpmValue.setBounds (f2.removeFromLeft (70));
        f2.removeFromLeft (14);
        exportWavButton.setBounds (f2.removeFromLeft (130));
        f2.removeFromLeft (8);
        exportMidiButton.setBounds (f2.removeFromLeft (130));
        f2.removeFromLeft (20);
        dragWav.setBounds (f2.removeFromLeft (140));
        f2.removeFromLeft (8);
        dragMidi.setBounds (f2.removeFromLeft (140));
    }

    const int waveH = juce::jlimit (150, 300, (int) (r.getHeight() * 0.40f));
    waveform.setBounds (r.removeFromTop (waveH));
    hint.setBounds (r.removeFromTop (20));
    {
        auto sr = r.removeFromTop (30).reduced (0, 2);
        stemsLabel.setBounds (sr.removeFromLeft (80));
        for (int i = 0; i < redrum::numStems; ++i)
        {
            stemButtons[i].setBounds (sr.removeFromLeft (110));
            sr.removeFromLeft (6);
        }
        exportStemsButton.setBounds (sr.removeFromRight (140));
    }
    r.removeFromTop (6);
    slotViewport.setBounds (r);
    const int rowH = 56;
    slotContainer.setSize (r.getWidth() - (rows.size() * rowH > (size_t) r.getHeight() ? slotViewport.getScrollBarThickness() : 0),
                           (int) rows.size() * rowH);
    for (size_t i = 0; i < rows.size(); ++i)
        rows[i]->setBounds (0, (int) i * rowH, slotContainer.getWidth(), rowH);
}

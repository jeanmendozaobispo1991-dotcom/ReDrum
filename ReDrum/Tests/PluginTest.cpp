// Prueba completa del plugin sin DAW:  PluginTest loop.wav carpeta_samples captura.png
#include "../Source/PluginProcessor.h"
#include "../Source/PluginEditor.h"

static void waitUntilDone (ReDrumProcessor& p)
{
    for (int i = 0; i < 1500 && p.isWorking(); ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 4) { std::printf ("uso: PluginTest loop.wav carpeta_samples captura.png\n"); return 1; }
    std::unique_ptr<ReDrumProcessor> p (static_cast<ReDrumProcessor*> (createPluginFilter()));
    p->prepareToPlay (48000, 512);
    juce::String err;
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    if (! p->loadLoop (juce::File (argv[1]), err)) { std::printf ("error: %s\n", err.toRawUTF8()); return 1; }
    waitUntilDone (*p);
    std::printf ("solo biblioteca: %d golpes, %d sonidos (%.1f s)\n", (int) p->getResult().hits.size(), (int) p->slots.size(),
                 (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0);
    const int added = p->addSamples ({ juce::File (argv[2]) });
    waitUntilDone (*p);
    const auto& r = p->getResult();
    std::printf ("con %d samples tuyos: %d golpes, %d sonidos, faltan %d\n", added, (int) r.hits.size(), (int) p->slots.size(), (int) r.missing.size());
    for (size_t i = 0; i < p->slots.size(); ++i)
        std::printf ("  %-26s %-6s %s%s\n", p->slots[i].label.toRawUTF8(), p->slots[i].category.toRawUTF8(),
                     p->slots[i].fromLibrary ? "biblioteca: " : "tuyo: ", p->slots[i].sampleName.toRawUTF8());

    juce::AudioBuffer<float> block (2, 512);
    juce::MidiBuffer midi;
    p->setPlaying (true);
    float peak = 0;
    for (int b = 0; b < 200; ++b) { block.clear(); p->processBlock (block, midi); peak = std::max (peak, block.getMagnitude (0, 512)); }
    std::printf ("pico al reproducir: %.3f\n", peak);
    p->setPlaying (false);
    auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory);
    std::printf ("exportar WAV: %d  MIDI: %d  BPM sugerido %.2f\n", (int) p->exportWav (tmp.getChildFile ("redrum_test.wav")),
                 (int) p->exportMidi (tmp.getChildFile ("redrum_test.mid"), p->suggestedBpm()), p->suggestedBpm());

    // editar un golpe y guardar/restaurar el proyecto
    if (r.hits.size() > 3) p->setHitSound (3, 0);
    juce::MemoryBlock state;
    p->getStateInformation (state);
    std::unique_ptr<ReDrumProcessor> q (static_cast<ReDrumProcessor*> (createPluginFilter()));
    q->prepareToPlay (48000, 512);
    q->setStateInformation (state.getData(), (int) state.getSize());
    waitUntilDone (*q);
    bool same = q->getResult().hits.size() == p->getResult().hits.size();
    for (size_t i = 0; same && i < q->getResult().hits.size(); ++i)
        same = std::abs (q->getResult().hits[i].time - p->getResult().hits[i].time) < 1e-4 && q->getResult().hits[i].inst == p->getResult().hits[i].inst;
    std::printf ("proyecto restaurado: golpes iguales=%d samples=%d\n", (int) same, q->getSampleFiles().size());

    {
        std::unique_ptr<juce::AudioProcessorEditor> ed (p->createEditor());
        ed->setSize (1120, 880);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (200);
        auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 1.0f);
        juce::File out (argv[3]);
        out.deleteFile();
        juce::FileOutputStream os (out);
        juce::PNGImageFormat().writeImageToStream (img, os);
    }
    return 0;
}

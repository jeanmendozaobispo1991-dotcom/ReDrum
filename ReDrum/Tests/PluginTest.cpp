// Prueba completa del plugin sin DAW: carga loop, analiza, pone samples, exporta,
// guarda/restaura estado y saca una captura de la interfaz.
#include "../Source/PluginProcessor.h"
#include "../Source/PluginEditor.h"

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 3) { std::printf ("uso: PluginTest carpeta captura.png\n"); return 1; }
    juce::File dir (argv[1]);
    std::unique_ptr<ReDrumProcessor> p (static_cast<ReDrumProcessor*> (createPluginFilter()));
    p->prepareToPlay (48000, 512);
    juce::String err;
    if (! p->loadLoop (dir.getChildFile ("test_loop_malo.wav"), err)) { std::printf ("error: %s\n", err.toRawUTF8()); return 1; }
    for (int i = 0; i < 200 && p->isAnalysing(); ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
    std::printf ("sonidos: %d golpes: %d\n", (int) p->slots.size(), (int) p->getAnalysis().hits.size());

    std::map<juce::String, juce::String> fileFor { { "Kick", "kick" }, { "Snare", "snare" }, { "Clap", "clap" },
        { "Hi-Hat cerrado", "hat" }, { "Hi-Hat abierto", "openhat" }, { "Conga / Bongo", "conga" } };
    for (int i = 0; i < (int) p->slots.size(); ++i)
    {
        auto it = fileFor.find (p->slots[(size_t) i].category);
        if (it == fileFor.end() || i == (int) p->slots.size() - 1) continue; // dejar la ultima vacia para ver el estado vacio
        if (! p->loadSlotSample (i, dir.getChildFile ("sample_" + it->second + ".wav"), err)) std::printf ("error sample: %s\n", err.toRawUTF8());
    }

    // audio: reproducir unos bloques
    juce::AudioBuffer<float> block (2, 512);
    juce::MidiBuffer midi;
    p->setPlaying (true);
    float peak = 0;
    for (int b = 0; b < 200; ++b) { block.clear(); p->processBlock (block, midi); peak = std::max (peak, block.getMagnitude (0, 512)); }
    std::printf ("pico de salida al reproducir: %.3f\n", peak);

    std::printf ("exportar WAV: %d  MIDI: %d  bpm sugerido: %.2f\n",
                 (int) p->exportWav (dir.getChildFile ("plugin_export.wav")), (int) p->exportMidi (dir.getChildFile ("plugin_export.mid"), p->suggestedBpm()), p->suggestedBpm());

    // estado
    p->setHitSound (3, 0);
    juce::MemoryBlock state;
    p->getStateInformation (state);
    std::unique_ptr<ReDrumProcessor> q (static_cast<ReDrumProcessor*> (createPluginFilter()));
    q->setStateInformation (state.getData(), (int) state.getSize());
    int same = q->getAnalysis().hits.size() == p->getAnalysis().hits.size();
    for (size_t i = 0; same && i < q->getAnalysis().hits.size(); ++i)
        same = q->getAnalysis().hits[i].position == p->getAnalysis().hits[i].position && q->getAnalysis().hits[i].sound == p->getAnalysis().hits[i].sound;
    int samples = 0; for (auto& s : q->slots) samples += s.hasSample();
    std::printf ("estado restaurado: golpes iguales=%d casillas=%d con sample=%d\n", same, (int) q->slots.size(), samples);

    {
        std::unique_ptr<juce::AudioProcessorEditor> ed (p->createEditor());
        ed->setSize (1040, 720);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
        auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 1.0f);
        juce::File out (argv[2]);
        out.deleteFile();
        juce::FileOutputStream os (out);
        juce::PNGImageFormat().writeImageToStream (img, os);
        std::printf ("captura: %s\n", out.getFullPathName().toRawUTF8());
    }
    return 0;
}

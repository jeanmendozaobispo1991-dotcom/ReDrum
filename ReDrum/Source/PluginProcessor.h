#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>
#include "Analyzer.h"
#include "Separator.h"

// Una casilla: un sonido detectado en el loop y el sample del usuario que lo reemplaza.
struct Slot
{
    juce::String label;               // nombre visible (Kick, Snare 2...)
    juce::String category;            // tipo base, para el MIDI
    juce::File file;                  // sample de reemplazo
    juce::AudioBuffer<float> sample;  // audio del sample
    double sampleRate = 44100.0;
    float volume = 1.0f;
    bool hasSample() const { return sample.getNumSamples() > 0; }
};

class ReDrumProcessor : public juce::AudioProcessor,
                        public juce::ChangeBroadcaster,
                        private juce::Thread,
                        private juce::AsyncUpdater
{
public:
    ReDrumProcessor();
    ~ReDrumProcessor() override;

    // ---- AudioProcessor ----
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "ReDrum"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    // ---- Funciones para la interfaz (hilo de mensajes) ----
    bool loadLoop (const juce::File& file, juce::String& error);
    void startAnalysis();
    bool isAnalysing() const { return analysing.load(); }

    bool loadSlotSample (int slot, const juce::File& file, juce::String& error);
    void clearSlotSample (int slot);
    void setSlotVolume (int slot, float volume);
    void setSlotLabel (int slot, const juce::String& label);

    void setHitSound (int hit, int sound);
    void removeHit (int hit);
    void addHit (juce::int64 position, int sound);
    void moveHit (int hit, juce::int64 newPosition, int newSound); // arrastrar un bloque
    void rerender();

    void auditionOriginal (int slot);
    void auditionSample (int slot);
    void auditionStem (int stem);      // reproduce un stem completo (otra vez = detener)
    int getAuditionStem();             // -1 si no suena ningun stem
    bool hasStems() const { return analysis.stems.size() == (size_t) redrum::numStems; }
    bool exportStems (const juce::File& folder);

    void setPlaying (bool shouldPlay);
    bool isPlaying() const { return playing.load(); }
    double getPlayPositionSeconds() const;

    bool exportWav (const juce::File& file);
    bool exportMidi (const juce::File& file, double bpm);
    juce::File writeTempWav();
    juce::File writeTempMidi (double bpm);
    double suggestedBpm() const;

    const redrum::Analysis& getAnalysis() const { return analysis; }
    const juce::AudioBuffer<float>& getLoop() const { return loop; }
    const juce::AudioBuffer<float>& getRendered() const { return rendered; }
    double getLoopRate() const { return loopRate; }
    juce::File getLoopFile() const { return loopFile; }
    bool hasLoop() const { return loop.getNumSamples() > 0; }
    bool hasRendered() const;

    std::vector<Slot> slots;
    redrum::AnalysisSettings settings;
    bool useDynamics = true;
    bool wrapTails = true;

    juce::AudioProcessorValueTreeState apvts;
    juce::AudioFormatManager formats;

private:
    void run() override;               // hilo de analisis
    void handleAsyncUpdate() override; // aplica el resultado en el hilo de mensajes
    void applyAnalysis (redrum::Analysis result, bool keepSamples);
    void rebuildPlayBuffers();
    void setAudition (const juce::AudioBuffer<float>& buffer, double rate);
    bool loadAudio (const juce::File& f, juce::AudioBuffer<float>& out, double& rate, juce::String& error, double maxSeconds);
    static juce::String categoryFromLabel (const juce::String& label);

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    juce::File loopFile;
    juce::AudioBuffer<float> loop;      // loop original (estereo o mono)
    double loopRate = 44100.0;
    redrum::Analysis analysis;
    juce::AudioBuffer<float> rendered;  // loop rehecho a la frecuencia del loop

    // analisis en segundo plano
    std::atomic<bool> analysing { false };
    juce::CriticalSection resultLock;
    std::unique_ptr<redrum::Analysis> pendingResult;
    juce::AudioBuffer<float> analysisInput;
    redrum::AnalysisSettings analysisSettings;

    // reproduccion (protegida con un SpinLock; el hilo de audio nunca espera)
    juce::SpinLock playLock;
    std::unique_ptr<juce::AudioBuffer<float>> playOriginal, playRendered, playAudition;
    juce::int64 playPos = 0, auditionPos = 0;
    int auditionStemIndex = -1;
    std::atomic<bool> playing { false };
    std::atomic<double> hostRate { 44100.0 };
    std::atomic<double> hostBpm { 0.0 };
    std::atomic<juce::int64> displayPos { 0 };

    std::atomic<float>* monitorParam = nullptr;
    std::atomic<float>* levelParam = nullptr;
    std::atomic<float>* followParam = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ReDrumProcessor)
};

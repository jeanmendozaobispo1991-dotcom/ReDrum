#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>
#include "Analyzer.h"
#include "Rebuilder.h"

// Una fila de la interfaz: un instrumento del rehecho (articulacion + afinacion).
struct Slot
{
    juce::String label;       // nombre visible
    juce::String category;    // familia: kick, ruido o tonal
    juce::String sampleName;  // de que sample sale
    bool fromLibrary = false;
    float volume = 1.0f;
    bool hasSample() const { return true; }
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
    int addSamples (const juce::Array<juce::File>& filesOrFolders);  // devuelve cuantos se agregaron
    void clearSamples();
    const juce::Array<juce::File>& getSampleFiles() const { return sampleFiles; }
    void setIncludeLibrary (bool shouldInclude);
    bool getIncludeLibrary() const { return includeLibrary; }

    void startRebuild();
    bool isWorking() const { return working.load(); }
    juce::String getProgressText();
    juce::String getLastError() const { return lastError; }

    void setSlotVolume (int slot, float volume);
    void setHitSound (int hit, int sound);
    void removeHit (int hit);
    void addHit (juce::int64 position, int sound);
    void moveHit (int hit, juce::int64 newPosition, int newSound);
    void rerender();

    void auditionOriginal (int slot);
    void auditionSample (int slot);
    void auditionMissing();
    void stopAudition();

    void setPlaying (bool shouldPlay);
    bool isPlaying() const { return playing.load(); }
    double getPlayPositionSeconds() const;

    bool exportWav (const juce::File& file);
    bool exportMidi (const juce::File& file, double bpm);
    juce::File writeTempWav();
    juce::File writeTempMidi (double bpm);
    double suggestedBpm() const;

    const redrum::Analysis& getAnalysis() const { return analysis; }
    const redrum::RebuildResult& getResult() const { return result; }
    const juce::AudioBuffer<float>& getLoop() const { return loop; }
    const juce::AudioBuffer<float>& getRendered() const { return rendered; }
    double getLoopRate() const { return loopRate; }
    juce::File getLoopFile() const { return loopFile; }
    bool hasLoop() const { return loop.getNumSamples() > 0; }
    bool hasRendered() const { return rendered.getNumSamples() > 0 && ! result.hits.empty(); }

    std::vector<Slot> slots;
    redrum::RebuildSettings settings;
    juce::AudioProcessorValueTreeState apvts;
    juce::AudioFormatManager formats;

private:
    void run() override;               // hilo del rehecho
    void handleAsyncUpdate() override; // aplica el resultado en el hilo de mensajes
    void syncView();                   // pasa el resultado a la vista (golpes y filas)
    void sortHits();
    void rebuildPlayBuffers();
    void setAudition (const juce::AudioBuffer<float>& buffer, double rate);
    bool loadAudio (const juce::File& f, juce::AudioBuffer<float>& out, double& rate, juce::String& error, double maxSeconds);
    void setProgress (const juce::String& text);

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    juce::File loopFile;
    juce::AudioBuffer<float> loop;
    redrum::Mono loopMono;
    double loopRate = 44100.0;
    juce::Array<juce::File> sampleFiles;
    bool includeLibrary = true;

    redrum::RebuildResult result;
    redrum::Mono renderedMono;
    juce::AudioBuffer<float> rendered;
    redrum::Analysis analysis;         // vista: golpes y sonidos para la interfaz

    // trabajo en segundo plano
    std::atomic<bool> working { false };
    juce::CriticalSection jobLock;
    std::unique_ptr<redrum::RebuildResult> pendingResult;
    redrum::Mono jobLoop;
    double jobRate = 44100.0;
    juce::Array<juce::File> jobFiles;
    bool jobLibrary = true;
    redrum::RebuildSettings jobSettings;
    juce::String progressText, lastError;
    std::map<juce::String, float> savedVolumes;
    juce::String pendingHitsState;     // golpes editados guardados en el proyecto

    // reproduccion (protegida con un SpinLock; el hilo de audio nunca espera)
    juce::SpinLock playLock;
    std::unique_ptr<juce::AudioBuffer<float>> playOriginal, playRendered, playAudition;
    juce::int64 playPos = 0, auditionPos = 0;
    std::atomic<bool> playing { false };
    std::atomic<double> hostRate { 44100.0 };
    std::atomic<double> hostBpm { 0.0 };
    std::atomic<juce::int64> displayPos { 0 };

    std::atomic<float>* monitorParam = nullptr;
    std::atomic<float>* levelParam = nullptr;
    std::atomic<float>* followParam = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ReDrumProcessor)
};

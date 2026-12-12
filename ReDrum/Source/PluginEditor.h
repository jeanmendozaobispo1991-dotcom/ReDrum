#pragma once

#include <juce_audio_utils/juce_audio_utils.h>
#include "PluginProcessor.h"

namespace ui
{
juce::Colour slotColour (int index);

// Forma de onda del loop original (arriba) y del loop rehecho (abajo) con los golpes marcados.
class WaveformView : public juce::Component, private juce::Timer
{
public:
    explicit WaveformView (ReDrumProcessor& p);
    void refresh();
    void paint (juce::Graphics&) override;
    void resized() override { refresh(); }
    void mouseDown (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override { hovered = -1; repaint(); }

private:
    void timerCallback() override;
    int hitAt (juce::Point<float> p) const;
    juce::Point<float> markerPos (int hit) const;
    void computePeaks (const juce::AudioBuffer<float>& b, std::vector<std::pair<float, float>>& out, int width);

    ReDrumProcessor& proc;
    std::vector<std::pair<float, float>> peaksOrig, peaksNew;
    std::vector<int> stackIndex;
    juce::Rectangle<float> laneOrig, laneNew;
    int hovered = -1;
    double lastPlayPos = -1;
};

// Vista tipo Melodyne: una fila por sonido y un bloque por golpe (tamano = fuerza).
// Arrastrar un bloque a otra fila lo cambia de sonido; de lado, lo mueve en el tiempo.
// Doble clic en un espacio vacio agrega un golpe; clic derecho o Supr lo borra.
class LanesView : public juce::Component, private juce::Timer
{
public:
    explicit LanesView (ReDrumProcessor& p);
    void refresh() { repaint(); }
    int preferredHeight() const;
    void paint (juce::Graphics&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override { hovered = -1; repaint(); }
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    void timerCallback() override;
    juce::Rectangle<float> grid() const;
    float rowHeight() const;
    juce::Rectangle<float> blobRect (int hit) const;
    int hitAt (juce::Point<float> p) const;
    int rowAt (float y) const;
    juce::int64 positionAt (float x) const;

    ReDrumProcessor& proc;
    int hovered = -1, selected = -1, dragging = -1;
    juce::Point<float> dragOffset, dragNow;
    bool dragMoved = false;
    double lastPlayPos = -1;
};

// Una casilla: un sonido detectado y el sample que lo reemplaza.
class SlotRow : public juce::Component, public juce::FileDragAndDropTarget
{
public:
    SlotRow (ReDrumProcessor& p, int index, std::function<void (const juce::String&)> onMessage);
    void refresh();
    void paint (juce::Graphics&) override;
    void resized() override;
    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void filesDropped (const juce::StringArray& files, int, int) override;
    void fileDragEnter (const juce::StringArray&, int, int) override { dragOver = true; repaint(); }
    void fileDragExit (const juce::StringArray&) override { dragOver = false; repaint(); }

private:
    void chooseFile();
    ReDrumProcessor& proc;
    const int index;
    std::function<void (const juce::String&)> message;
    juce::ComboBox name;
    juce::Label count;
    juce::TextButton playOrig, sampleButton, playMine, clear;
    juce::Slider volume;
    std::unique_ptr<juce::FileChooser> chooser;
    bool dragOver = false;
};

// Boton que se puede arrastrar al DAW (crea el archivo al empezar a arrastrar).
class DragOutButton : public juce::TextButton
{
public:
    DragOutButton (const juce::String& text, std::function<juce::File()> makeFile);
    void mouseDrag (const juce::MouseEvent&) override;
private:
    std::function<juce::File()> make;
    bool dragging = false;
};
} // namespace ui

class ReDrumEditor : public juce::AudioProcessorEditor,
                     public juce::FileDragAndDropTarget,
                     public juce::DragAndDropContainer,
                     private juce::ChangeListener,
                     private juce::Timer
{
public:
    explicit ReDrumEditor (ReDrumProcessor&);
    ~ReDrumEditor() override;

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;

    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void filesDropped (const juce::StringArray& files, int, int) override;
    void fileDragEnter (const juce::StringArray&, int, int) override { dragOver = true; repaint(); }
    void fileDragExit (const juce::StringArray&) override { dragOver = false; repaint(); }

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void refreshAll();
    void rebuildSlots();
    void chooseLoop();
    void showMessage (const juce::String& text);
    void updateMonitorButtons();
    void updateStemButtons();
    double currentBpm() const;

    ReDrumProcessor& proc;
    juce::LookAndFeel_V4 laf;

    juce::TextButton loadLoopButton, analyseButton;
    juce::Label loopName, status, sensLabel, sepLabel;
    juce::Slider sensitivity, separation;
    juce::ToggleButton splitToggle, stemsToggle, refitToggle;
    juce::Label stemsLabel;
    juce::TextButton stemButtons[redrum::numStems];
    juce::TextButton exportStemsButton;

    ui::WaveformView waveform;
    ui::LanesView lanes;
    juce::Label hint;

    juce::Viewport slotViewport;
    juce::Component slotContainer;
    std::vector<std::unique_ptr<ui::SlotRow>> rows;

    juce::TextButton playButton, monitorOrig, monitorNew, exportWavButton, exportMidiButton;
    juce::ToggleButton followToggle, dynamicsToggle, wrapToggle;
    juce::Slider level;
    juce::Label levelLabel, bpmLabel, bpmValue;
    ui::DragOutButton dragWav, dragMidi;

    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> followAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> levelAttach;
    std::unique_ptr<juce::FileChooser> chooser;

    juce::String transientMessage;
    juce::uint32 messageTime = 0;
    bool dragOver = false;
    int spinner = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ReDrumEditor)
};

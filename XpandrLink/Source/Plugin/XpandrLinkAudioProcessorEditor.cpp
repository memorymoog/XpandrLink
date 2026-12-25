#include "XpandrLinkAudioProcessorEditor.h"

XpandrLinkAudioProcessorEditor::XpandrLinkAudioProcessorEditor (XpandrLinkAudioProcessor& p)
    : AudioProcessorEditor (p),
      processor (p),
      mainComponent (p.getMidiEngine(), p.getModAssignmentLogic())
{
    // Read first: the resize limits below already trigger resized(), which overwrites it.
    const int w = p.editorWidth > 0 ? p.editorWidth : kDesignW;
    addAndMakeVisible (mainComponent);
    setResizable (true, true);
    setResizeLimits (1024, 640, 1920, 1200);
    if (auto* c = getConstrainer())
        c->setFixedAspectRatio (kDesignW / (double) kDesignH);
    setSize (w, juce::roundToInt (w * (double) kDesignH / kDesignW));
}

XpandrLinkAudioProcessorEditor::~XpandrLinkAudioProcessorEditor() {}

void XpandrLinkAudioProcessorEditor::resized()
{
    processor.editorWidth = getWidth();
    mainComponent.setBounds (0, 0, kDesignW, kDesignH);
    float scale = juce::jmin ((float) getWidth()  / kDesignW,
                              (float) getHeight() / kDesignH);
    mainComponent.setTransform (juce::AffineTransform::scale (scale));
}

// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2021 Jesse Chappell


#pragma once

#include <JuceHeader.h>

#include "SonoLookAndFeel.h"
#include "SonoDrawableButton.h"
#include "EffectsBaseView.h"
#include "EffectParams.h"
#include "SonoChoiceButton.h"

#include "SonobusPluginProcessor.h"
#include "SbTextFit.h"
#include "ScreenReaderAnnouncer.h"

//==============================================================================
/*
*/
class VDONinjaView    : public EffectsBaseView, public SonoChoiceButton::Listener
{
public:
    VDONinjaView(SonobusAudioProcessor & processor_)  : processor(processor_)
    {
        modeInfoLabel.setText(TRANS("Mode:"), dontSendNotification);
        modeInfoLabel.setJustificationType(Justification::centredLeft);

        roomModeButton.setButtonText(TRANS("Room"));
        roomModeButton.setTooltip(TRANS("Everyone on this stage who opens video joins the same video room, also when they come later"));
        roomModeButton.setConnectedEdges(Button::ConnectedOnRight);
        roomModeButton.setRadioGroupId(1);
        roomModeButton.onClick = [this]() {
            processor.getVideoLinkInfo().roomMode = true;
            updateState();
            resized();
            speakSoon(roomInfoLabel.getText());
        };
        
        pushViewButton.setButtonText(TRANS("Push/View"));
        pushViewButton.setTooltip(TRANS("Push/View shows only the players who are on the stage when you open the link. A player who joins later is not seen until you open a new link."));
        pushViewButton.setConnectedEdges(Button::ConnectedOnLeft);
        pushViewButton.setRadioGroupId(1);
        pushViewButton.onClick = [this]() {
            processor.getVideoLinkInfo().roomMode = false;
            updateState();
            resized();
            if (onRowsChanged) onRowsChanged();
            speakSoon(roomInfoLabel.getText());
        };


        roomInfoLabel.setJustificationType(Justification::centredLeft);
        roomInfoLabel.setFont(13);
        roomInfoLabel.setMinimumHorizontalScale(0.8f);

        advancedButton.setButtonText(TRANS("Advanced: Push/View, a fixed list of players"));
        advancedButton.setTooltip(TRANS("Shows the choice between the video room and a fixed list of players"));
        advancedButton.onClick = [this]() {
            showAdvanced = advancedButton.getToggleState();
            updateState();
            resized();
            if (onRowsChanged) onRowsChanged();
        };

        directorButton.setButtonText(TRANS("Be Director"));
        directorButton.setTooltip(TRANS("The room mode director can get direct feeds and control various options, can be used for setting up streaming"));
        directorButton.onClick = [this]() {
            processor.getVideoLinkInfo().beDirector = directorButton.getToggleState();
            refreshURL();
        };


        camscreenInfoLabel.setText(TRANS("Source:"), dontSendNotification);
        camscreenInfoLabel.setJustificationType(Justification::centredLeft);

        webcamButton.setButtonText(TRANS("Webcam"));
        webcamButton.setTooltip(TRANS("Link will take you directly to webcam configuration of VDO.Ninja"));
        webcamButton.setConnectedEdges(Button::ConnectedOnRight);
        webcamButton.setRadioGroupId(2);
        webcamButton.onClick = [this]() {
            processor.getVideoLinkInfo().screenShareMode = false;
            updateState();
            resized();
        };

        screenshareButton.setButtonText(TRANS("Screenshare"));
        screenshareButton.setTooltip(TRANS("Link will allow you to do screensharing only, which you can use separately from the webcam link in a separate browser window. Useful for when you want to do both in the same group."));
        screenshareButton.setConnectedEdges(Button::ConnectedOnLeft);
        screenshareButton.setRadioGroupId(2);
        screenshareButton.onClick = [this]() {
            processor.getVideoLinkInfo().screenShareMode = true;
            updateState();
            resized();
        };

        //largescreenButton.setButtonText(TRANS("Large View"));
        //largescreenButton.setTooltip(TRANS("Select this to make your screen share show up larger than normal for other users"));
        //largescreenButton.onClick = [this]() {
        //    processor.getVideoLinkInfo().largeShare = largescreenButton.getToggleState();
        //    refreshURL();
        //};

        pushViewModeButton.setTooltip(TRANS("Choose whether to send and receive video, or either one only"));
        pushViewModeButton.addItem(TRANS("Push and View"), SonobusAudioProcessor::VideoLinkInfo::PushAndView);
        pushViewModeButton.addItem(TRANS("Push Only"), SonobusAudioProcessor::VideoLinkInfo::PushOnly);
        pushViewModeButton.addItem(TRANS("View Only"), SonobusAudioProcessor::VideoLinkInfo::ViewOnly);
        pushViewModeButton.addChoiceListener(this);
        pushViewModeButton.setTitle(TRANS("Video mode"));

        videoInfoLabel.setText(TRANS("Video:"), dontSendNotification);
        videoInfoLabel.setJustificationType(Justification::centredLeft);

        resolutionButton.setTooltip(TRANS("The picture size you send"));
        resolutionButton.addItem(TRANS("720p"), 0);
        resolutionButton.addItem(TRANS("1080p"), 1);
        resolutionButton.addItem(TRANS("4K"), 2);
        resolutionButton.addChoiceListener(this);
        resolutionButton.setTitle(TRANS("Resolution"));

        frameRateButton.setTooltip(TRANS("The frames per second you send"));
        frameRateButton.addItem(TRANS("30 fps"), 30);
        frameRateButton.addItem(TRANS("60 fps"), 60);
        frameRateButton.addChoiceListener(this);
        frameRateButton.setTitle(TRANS("Frame rate"));

        bitrateButton.setTooltip(TRANS("The video bitrate you send to each player watching you. Your upload is shared with the audio, so keep it modest on a busy stage."));
        bitrateButton.addItem(TRANS("Low 2.5 Mbps"), 2500);
        bitrateButton.addItem(TRANS("Medium 5 Mbps"), 5000);
        bitrateButton.addItem(TRANS("High 8 Mbps"), 8000);
        bitrateButton.addChoiceListener(this);
        bitrateButton.setTitle(TRANS("Video bitrate"));

        uploadLabel.setJustificationType(Justification::centredLeft);
        uploadLabel.setFont(13);
        uploadLabel.setColour(Label::textColourId, Colour(0xbbffffff));


        copyLinkButton.setButtonText(TRANS("Copy Link"));
        copyLinkButton.setTooltip(TRANS("Copies YOUR link to the clipboard. The link is unique to this player (its own stream ID) - every player must open the link from their own SonoBus RP, do not pass one link around."));
        copyLinkButton.onClick = [this]() {
            SystemClipboard::copyTextToClipboard(urlEditor.getText());
        };

        showNamesButton.setButtonText(TRANS("Show Names"));
        showNamesButton.onClick = [this]() {
            processor.getVideoLinkInfo().showNames = showNamesButton.getToggleState();
            refreshURL();
        };

        openLinkButton.setButtonText(TRANS("Join Video in Browser"));
        openLinkButton.setColour(TextButton::buttonColourId, Colour::fromFloatRGBA(0.1, 0.4, 0.6, 0.6));
        //openLinkButtonsetColour(TextButton::buttonOnColourId, Colour::fromFloatRGBA(0.6, 0.4, 0.6, 0.6));
        openLinkButton.setColour(SonoTextButton::outlineColourId, Colour::fromFloatRGBA(0.5, 0.5, 0.5, 0.4));
        openLinkButton.setTooltip(TRANS("Open VDO.Ninja group URL in the default web browser"));
        openLinkButton.onClick = [this]() {
            URL url = generateURL();
            url.launchInDefaultBrowser();
        };

        moreInfoButton.setButtonText(TRANS("More Info..."));
        moreInfoButton.setTooltip(TRANS("Open VDO.Ninja documentation in browser"));
        moreInfoButton.setAlpha(0.65f);
        moreInfoButton.onClick = [this]() {
            URL url("https://docs.vdo.ninja");
            url.launchInDefaultBrowser();
        };

        
        linkLabel.setText(TRANS("Link:"), dontSendNotification);
        linkLabel.setJustificationType(Justification::centredRight);

        customInfoLabel.setText(TRANS("Extra Parameters:"), dontSendNotification);
        customInfoLabel.setJustificationType(Justification::centredLeft);
        customInfoLabel.setFont(14);
        customInfoLabel.setMinimumHorizontalScale(1.0f);

        customFieldEditor.setFont(Font(14 * SonoLookAndFeel::getFontScale()));
        customFieldEditor.setTitle(TRANS("Extra link options"));
        customFieldEditor.setTooltip(TRANS("Enter extra URL parameters here (separated with &), for more details see Advanced Options in the VDO.Ninja documentation"));
        customFieldEditor.setTextToShowWhenEmpty(TRANS("optional"), Colour(0x44ffffff));
        customFieldEditor.onTextChange = [this] () {
            processor.getVideoLinkInfo().extraParams = customFieldEditor.getText();
            refreshURL();
            // Spoken once the typing pauses; an empty text cancels a message that no longer holds
            if (customFieldEditor.hasKeyboardFocus(true)) speakSoon(droppedText(), 1200);
        };
        
        urlEditor.setReadOnly(true);
        urlEditor.setTitle(TRANS("Video link"));
        urlEditor.setCaretVisible(false);
        urlEditor.setFont(Font(14 * SonoLookAndFeel::getFontScale()));

#if JUCE_IOS
        infoLabel.setText(TRANS("VDO.Ninja is a high-quality web-based video streaming system."), dontSendNotification);
#else
        infoLabel.setText(TRANS("VDO.Ninja is a high-quality web-based video streaming system. Using with Chrome is highly recommended."), dontSendNotification);
#endif
        infoLabel.setJustificationType(Justification::centred);

        infoLabel.setFont(13);
        
        //modeInfoLabel.setText(TRANS("VDO Ninja Link"), dontSendNotification);

        
        // these are in the header component
        enableButton.setVisible(false);

        titleLabel.setFont(16);
        titleLabel.setText(TRANS("VDO.Ninja Link Generator"), dontSendNotification);
        titleLabel.setJustificationType(Justification::centred);
        titleLabel.setAccessible(false);
        
        dragButton.setVisible(false);

        addAndMakeVisible(roomModeButton);
        addAndMakeVisible(pushViewButton);
        addAndMakeVisible(modeInfoLabel);
        addAndMakeVisible(roomInfoLabel);
        addAndMakeVisible(advancedButton);
        addAndMakeVisible(customFieldEditor);
        addAndMakeVisible(customInfoLabel);
        addAndMakeVisible(urlEditor);
        //addAndMakeVisible(linkLabel);
        addAndMakeVisible(copyLinkButton);
        addAndMakeVisible(openLinkButton);
        addAndMakeVisible(infoLabel);
        addAndMakeVisible(moreInfoButton);
        addAndMakeVisible(showNamesButton);
        addChildComponent(directorButton);
        addAndMakeVisible(screenshareButton);
        addAndMakeVisible(webcamButton);
        addAndMakeVisible(camscreenInfoLabel);
        //addAndMakeVisible(largescreenButton);
        addAndMakeVisible(pushViewModeButton);
        addAndMakeVisible(videoInfoLabel);
        addAndMakeVisible(resolutionButton);
        addAndMakeVisible(frameRateButton);
        addAndMakeVisible(bitrateButton);
        addAndMakeVisible(uploadLabel);

        addAndMakeVisible(titleLabel);

        //addAndMakeVisible(headerComponent);
        //addHeaderListener(this);

        updateState();
    }

    ~VDONinjaView()
    {
    }

    void resized() override
    {
        int minKnobWidth = 54;
        int minitemheight = 32;
        int knoblabelheight = 18;
        int knobitemheight = 62;
        int enablewidth = 44;
        int headerheight = 44;
        int buttwidth = 100;
        int smallbuttwidth = 80;
        int smalltoggwidth = 60;
        int labwidth = 60;
        int autobuttwidth = 150;

#if JUCE_IOS || JUCE_ANDROID
        // make the button heights a bit more for touchscreen purposes
        minitemheight = 40;
        knobitemheight = 80;
        headerheight = 50;
        smallbuttwidth = 70;
        smalltoggwidth = 50;
#endif

        const auto & state = processor.getVideoLinkInfo();

        // Captions take their measured width. The row captions share one column so the controls start at the same x.
        labwidth = jmax(jmax(SbTextFit::labelWidth(modeInfoLabel), SbTextFit::labelWidth(camscreenInfoLabel)),
                        jmax(SbTextFit::labelWidth(customInfoLabel), SbTextFit::labelWidth(videoInfoLabel)));
        const int directorwidth = SbTextFit::toggleWidth(directorButton, minitemheight);
        const int showNamesWidth = SbTextFit::toggleWidth(showNamesButton, minitemheight);
        const int openwidth = SbTextFit::buttonWidth(openLinkButton, minitemheight);
        const int copywidth = SbTextFit::buttonWidth(copyLinkButton, minitemheight);
        const int moreinfowidth = SbTextFit::buttonWidth(moreInfoButton, minitemheight - 2);
        // choice button: its label sits at x 4 and leaves 22 for the arrow, inside the label border
        const int choicewidth = SbTextFit::widestText(Font(15.0f * SonoLookAndFeel::getFontScale()),
                                                      { TRANS("Push and View"), TRANS("Push Only"), TRANS("View Only") }) + 22 + 10 + 2;

        const int advancedwidth = SbTextFit::toggleWidth(advancedButton, minitemheight);
        const bool modeRowShown = advancedShown(state);

        // What joining means, with the director switch; the mode choice sits under Advanced.
        FlexBox roomBox;
        roomBox.flexDirection = FlexBox::Direction::row;
        roomBox.items.add(FlexItem(4, 4).withMargin(0).withFlex(0));
        roomBox.items.add(FlexItem(minKnobWidth, minitemheight, roomInfoLabel).withMargin(0).withFlex(1));
        if (state.roomMode) {
            roomBox.items.add(FlexItem(6, 4).withMargin(0).withFlex(0));
            roomBox.items.add(FlexItem(directorwidth, minitemheight, directorButton).withMargin(0).withFlex(0));
        }

        FlexBox advBox;
        advBox.flexDirection = FlexBox::Direction::row;
        advBox.items.add(FlexItem(4, 4).withMargin(0).withFlex(0));
        advBox.items.add(FlexItem(advancedwidth, minitemheight, advancedButton).withMargin(0).withFlex(0));
        advBox.items.add(FlexItem(4, 4).withMargin(0).withFlex(1));

        FlexBox modeBox;
        modeBox.flexDirection = FlexBox::Direction::row;
        modeBox.items.add(FlexItem(4, 4).withMargin(0).withFlex(0));
        modeBox.items.add(FlexItem(labwidth, minitemheight, modeInfoLabel).withMargin(0).withFlex(0));
        modeBox.items.add(FlexItem(5, 4).withMargin(0));
        modeBox.items.add(FlexItem(smallbuttwidth, minitemheight, roomModeButton).withMargin(0).withFlex(1).withMaxWidth(130));
        modeBox.items.add(FlexItem(smallbuttwidth, minitemheight, pushViewButton).withMargin(0).withFlex(1).withMaxWidth(130));
        modeBox.items.add(FlexItem(6, 4).withMargin(0).withFlex(0));
        modeBox.items.add(FlexItem(choicewidth, minitemheight, pushViewModeButton).withMargin(0).withFlex(0.2).withMaxWidth(jmax(140, choicewidth)));
        modeBox.items.add(FlexItem(4, 4).withMargin(0).withFlex(1));

        FlexBox camBox;
        camBox.flexDirection = FlexBox::Direction::row;
        camBox.items.add(FlexItem(4, 4).withMargin(0).withFlex(0));
        camBox.items.add(FlexItem(labwidth, minitemheight, camscreenInfoLabel).withMargin(0).withFlex(0));
        camBox.items.add(FlexItem(5, 4).withMargin(0));
        camBox.items.add(FlexItem(smallbuttwidth, minitemheight, webcamButton).withMargin(0).withFlex(1).withMaxWidth(130));
        camBox.items.add(FlexItem(smallbuttwidth, minitemheight, screenshareButton).withMargin(0).withFlex(1).withMaxWidth(130));
        camBox.items.add(FlexItem(6, 4).withMargin(0).withFlex(1));
        //if (state.screenShareMode) {
        //    camBox.items.add(FlexItem(4, 4).withMargin(0).withFlex(0));
        //    camBox.items.add(FlexItem(smalltoggwidth, minitemheight, largescreenButton).withMargin(0).withFlex(0.2));
        //}

        const Font choiceFont(15.0f * SonoLookAndFeel::getFontScale());
        const int reswidth = SbTextFit::widestText(choiceFont, { TRANS("720p"), TRANS("1080p"), TRANS("4K") }) + 22 + 10 + 2;
        const int fpswidth = SbTextFit::widestText(choiceFont, { TRANS("30 fps"), TRANS("60 fps") }) + 22 + 10 + 2;
        const int ratewidth = SbTextFit::widestText(choiceFont, { TRANS("Low 2.5 Mbps"), TRANS("Medium 5 Mbps"), TRANS("High 8 Mbps") }) + 22 + 10 + 2;

        FlexBox videoBox;
        videoBox.flexDirection = FlexBox::Direction::row;
        videoBox.items.add(FlexItem(4, 4).withMargin(0).withFlex(0));
        videoBox.items.add(FlexItem(labwidth, minitemheight, videoInfoLabel).withMargin(0).withFlex(0));
        videoBox.items.add(FlexItem(5, 4).withMargin(0));
        videoBox.items.add(FlexItem(reswidth, minitemheight, resolutionButton).withMargin(0).withFlex(0));
        videoBox.items.add(FlexItem(6, 4).withMargin(0).withFlex(0));
        videoBox.items.add(FlexItem(fpswidth, minitemheight, frameRateButton).withMargin(0).withFlex(0));
        videoBox.items.add(FlexItem(6, 4).withMargin(0).withFlex(0));
        videoBox.items.add(FlexItem(ratewidth, minitemheight, bitrateButton).withMargin(0).withFlex(0));
        videoBox.items.add(FlexItem(4, 4).withMargin(0).withFlex(1));

        FlexBox uploadBox;
        uploadBox.flexDirection = FlexBox::Direction::row;
        uploadBox.items.add(FlexItem(4 + labwidth + 5, 4).withMargin(0).withFlex(0));
        uploadBox.items.add(FlexItem(minKnobWidth, 20, uploadLabel).withMargin(0).withFlex(1));

        FlexBox customBox;
        customBox.flexDirection = FlexBox::Direction::row;
        customBox.items.add(FlexItem(4, 4).withMargin(0));
        customBox.items.add(FlexItem(labwidth, minitemheight, customInfoLabel).withMargin(0).withFlex(0));
        customBox.items.add(FlexItem(5, 4).withMargin(0));
        customBox.items.add(FlexItem(minKnobWidth, minitemheight, customFieldEditor).withMargin(0).withFlex(1));
        customBox.items.add(FlexItem(6, 4).withMargin(0));
        customBox.items.add(FlexItem(showNamesWidth, minitemheight, showNamesButton).withMargin(0).withFlex(0));

        
        FlexBox editorBox;
        editorBox.flexDirection = FlexBox::Direction::row;
        //editorBox.items.add(FlexItem(12, 4).withMargin(0));
        //editorBox.items.add(FlexItem(minKnobWidth, minitemheight, linkLabel).withMargin(0).withFlex(0));
        editorBox.items.add(FlexItem(8, 4).withMargin(0));
        editorBox.items.add(FlexItem(minKnobWidth, minitemheight, urlEditor).withMargin(0).withFlex(1));

        FlexBox buttonBox;
        buttonBox.flexDirection = FlexBox::Direction::row;
        buttonBox.items.add(FlexItem(3, 4).withMargin(1).withFlex(1));
        buttonBox.items.add(FlexItem(openwidth, minitemheight, openLinkButton).withMargin(0).withFlex(2).withMaxWidth(jmax(200, openwidth)));
        buttonBox.items.add(FlexItem(12, 4).withMargin(0));
        buttonBox.items.add(FlexItem(copywidth, minitemheight, copyLinkButton).withMargin(0).withFlex(1).withMaxWidth(jmax(120, copywidth)));
        buttonBox.items.add(FlexItem(3, 4).withMargin(1).withFlex(1));

        FlexBox infoBox;
        infoBox.flexDirection = FlexBox::Direction::row;
        infoBox.items.add(FlexItem(6, 4).withMargin(1));
        infoBox.items.add(FlexItem(buttwidth, minitemheight, infoLabel).withMargin(0).withFlex(1));
        infoBox.items.add(FlexItem(8, 4).withMargin(0));
        infoBox.items.add(FlexItem(moreinfowidth, minitemheight, moreInfoButton).withMargin(1).withFlex(0));

        
        FlexBox mainBox;
        mainBox.items.clear();
        mainBox.flexDirection = FlexBox::Direction::column;
        mainBox.items.add(FlexItem(100, minitemheight, titleLabel).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(6, 6).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(100, minitemheight, buttonBox).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(6, 8).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(100, minitemheight, infoBox).withMargin(0).withFlex(1));
        mainBox.items.add(FlexItem(6, 14).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(100, minitemheight, roomBox).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(6, 8).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(100, minitemheight, camBox).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(6, 8).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(100, minitemheight, videoBox).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(6, 2).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(100, 20, uploadBox).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(6, 8).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(100, minitemheight, customBox).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(6, 8).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(100, minitemheight, advBox).withMargin(0).withFlex(0));
        if (modeRowShown) {
            mainBox.items.add(FlexItem(6, 4).withMargin(0).withFlex(0));
            mainBox.items.add(FlexItem(100, minitemheight, modeBox).withMargin(0).withFlex(0));
        }
        mainBox.items.add(FlexItem(6, 14).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(100, minitemheight, editorBox).withMargin(0).withFlex(0));
        mainBox.items.add(FlexItem(6, 4).withMargin(0).withFlex(0));

        mainBox.performLayout(getLocalBounds().reduced(2));
        
        int iph = 0;
        for (auto & item : mainBox.items) {
            iph += item.minHeight + item.margin.top + item.margin.bottom;
        }

        minBounds.setSize(280, iph + 10);
    }

    void choiceButtonSelected(SonoChoiceButton *comp, int index, int ident) override
    {
        auto & state = processor.getVideoLinkInfo();
        const String uploadBefore = uploadLabel.getText();
        if (comp == &resolutionButton)     state.resolution = ident;
        else if (comp == &frameRateButton) state.frameRate = ident;
        else if (comp == &bitrateButton)   state.videoBitrateKbps = ident;
        else                               state.pushViewMode = ident;
        if (!advancedAtDefault(state)) showAdvanced = true;
        advancedButton.setEnabled(advancedAtDefault(state));
        updateUploadText();
        refreshURL();
        // After the new choice itself has been read
        if (uploadLabel.getText() != uploadBefore) speakSoon(uploadLabel.getText());
    }

    // The fold stays open while anything inside it is away from its default.
    static bool advancedAtDefault(const SonobusAudioProcessor::VideoLinkInfo & state)
    {
        return state.roomMode && state.pushViewMode == SonobusAudioProcessor::VideoLinkInfo::PushAndView;
    }
    bool advancedShown(const SonobusAudioProcessor::VideoLinkInfo & state) const
    {
        return showAdvanced || !advancedAtDefault(state);
    }

    // What was left out of the Extra field, or empty.
    String droppedText() const
    {
        if (droppedExtra.isEmpty()) return {};
        return TRANS("Left out of Extra (the buttons above set it): KEYS").replace("KEYS", droppedExtra.joinIntoString(", "));
    }

    void updateUploadText()
    {
        const auto & state = processor.getVideoLinkInfo();
        const bool viewOnly = state.pushViewMode == SonobusAudioProcessor::VideoLinkInfo::ViewOnly;
        const String upload = viewOnly ? TRANS("View only: you send no video.")
                                       : TRANS("At most MBPS Mbps upload for each player watching you.")
                                             .replace("MBPS", String(state.videoBitrateKbps / 1000.0, state.videoBitrateKbps % 1000 ? 1 : 0));
        const String dropped = droppedText();
        uploadLabel.setText(viewOnly || dropped.isEmpty() ? upload : upload + "  " + dropped, dontSendNotification);

        // The line is plain text, not a Tab stop: screen readers get it with the controls it is about
        bitrateButton.setDescription(upload);
        customFieldEditor.setDescription(dropped);
    }

    // Speaks text to a screen reader after a pause, so it follows what the reader says about the control itself.
    // Only the last one counts.
    void speakSoon(const String & text, int delayMs = 700)
    {
        const int number = ++speakCount;
        Component::SafePointer<VDONinjaView> safe(this);
        Timer::callAfterDelay(delayMs, [safe, number, text]() {
            if (safe != nullptr && safe->speakCount == number && safe->isShowing())
                ScreenReaderAnnouncer::announce(safe.getComponent(), text, false);
        });
    }
    
    void updateState() {
        
        auto & state = processor.getVideoLinkInfo();
        
        pushViewButton.setToggleState(!state.roomMode, dontSendNotification);
        roomModeButton.setToggleState(state.roomMode, dontSendNotification);
        showNamesButton.setToggleState(state.showNames, dontSendNotification);
        directorButton.setToggleState(state.beDirector, dontSendNotification);
        customFieldEditor.setText(state.extraParams);

        webcamButton.setToggleState(!state.screenShareMode, dontSendNotification);
        screenshareButton.setToggleState(state.screenShareMode, dontSendNotification);
        //largescreenButton.setToggleState(state.largeShare, dontSendNotification);
        pushViewModeButton.setSelectedId(state.pushViewMode, dontSendNotification);
        resolutionButton.setSelectedId(state.resolution, dontSendNotification);
        frameRateButton.setSelectedId(state.frameRate, dontSendNotification);
        bitrateButton.setSelectedId(state.videoBitrateKbps, dontSendNotification);
        updateUploadText();

        directorButton.setVisible(state.roomMode);

        // A saved Push/View choice keeps its row in view.
        if (!advancedAtDefault(state)) showAdvanced = true;   // stays open after a return to the default
        const bool modeRowShown = advancedShown(state);
        advancedButton.setToggleState(modeRowShown, dontSendNotification);
        advancedButton.setEnabled(advancedAtDefault(state));
        modeInfoLabel.setVisible(modeRowShown);
        roomModeButton.setVisible(modeRowShown);
        pushViewButton.setVisible(modeRowShown);
        pushViewModeButton.setVisible(modeRowShown);
        roomInfoLabel.setText(state.roomMode
                              ? TRANS("Everyone on this stage who opens video joins the same video room")
                              : TRANS("Push/View is on (see Advanced): a fixed list of players, not the video room. A player who joins later is not seen."),
                              dontSendNotification);
        openLinkButton.setDescription(roomInfoLabel.getText());   // plain text beside it, no Tab stop
        //largescreenButton.setVisible(state.screenShareMode);
        //shareOnlyButton.setVisible(!state.roomMode);

        refreshURL();
    }

    void refreshURL()
    {
        auto url = generateURL();
        updateUploadText();

        urlEditor.setText(url.toString(true));
        urlEditor.setCaretPosition(0);
    }
    
    
private:
    
    URL generateURL() {
        String baseurl = "https://vdo.ninja/";
        StringPairArray params;
        auto & state = processor.getVideoLinkInfo();

        auto makeId = [this](const String & name, bool screenShare=false) {
            // Combine the group and the username, and take the first half of the MD5 hash
            // to compute a unique-ish, not-too-long, but reproducible by others ID for us
            auto pushsource = processor.getCurrentJoinedGroup() + name + (screenShare ? "@S" : "");
            auto pushid = MD5(pushsource.toUTF8());
            auto rawdata = pushid.getRawChecksumData();
            auto base64 = Base64::toBase64(rawdata.getData(), rawdata.getSize());
            base64 = base64.substring(0, base64.length()/2); // just make it 12 chars long
            // since this is a one-way thing, just replace any + / or = with X Y Z
            return std::move(base64.replaceCharacters("+/=", "XYZ"));
        };
        

        params.set("label", processor.getCurrentUsername());

        if (state.showNames) {
            params.set("sl", ""); // show labels
            params.set("fontsize", "40");
        }

        // mode specific stuff
        if (state.roomMode) {
            auto roomName = "SB_" + processor.getCurrentJoinedGroup();
            if (state.beDirector) {
                params.set("dir", roomName);
                params.set("sd", "");
            }
            else {
                params.set("room", roomName);

                if (state.screenShareMode) {
                    params.set("ss", ""); // go to screenshare automatically
                    params.set("nvb", ""); // no video button
                    params.set("nosettings", ""); // no settings button
                    params.set("ssb", ""); // allow changing screenshare later
                    params.set("smallshare", ""); // make it a small/normal share
                }
                else {
                    params.set("wc", ""); // go to webcam selection immediately
                    params.set("ssb", ""); // allow screenshare later
                }
            }

            if (state.pushViewMode == SonobusAudioProcessor::VideoLinkInfo::PushOnly) {
                params.set("view", ""); // means only push
            }

        }
        else {
            StringArray others;
            for (int i=0; i < processor.getNumberRemotePeers(); ++i) {
                auto name = processor.getRemotePeerUserName(i);
                others.add(makeId(name));
                others.add(makeId(name, true)); // and screenshare version
            }

            if (state.screenShareMode) {
                params.set("ss", ""); // go to screenshare automatically
                params.set("nvb", ""); // no video button
                params.set("ssb", ""); // allow changing screenshare later
                params.set("nosettings", ""); // no settings button
                params.set("smallshare", ""); // make it a small/normal share
            }
            else {
                params.set("wc", ""); // go to webcam selection immediately
                params.set("ssb", ""); // allow screenshare later
            }

            if (state.pushViewMode != SonobusAudioProcessor::VideoLinkInfo::PushOnly && others.size() > 0) {
                params.set("view", others.joinIntoString(","));
            }
        }

        // make sure no audio is possible, because we are doing the audio
        params.set("adevice", "0");
        params.set("nmb", ""); // no mic button
        params.set("nsb", ""); // no speaker button
        params.set("noaudio", "");
        params.set("deaf", "");
        params.set("noap", ""); // no audio processing
        params.set("nochat", ""); // No text chat in the video room, SonoBus RP has its own
        params.set("autohide", "");
        params.set("fsb", ""); // fullscreen button
        params.set("easyexit", ""); // leave without a confirmation prompt
        params.set("controlbarspace", ""); // control bar in its own strip, never over a video

        // password: the room name (SB_<group>) is guessable, so an open room lets anyone who knows the group name
        // watch cameras. Derive a deterministic password from the group via the same hash scheme as stream IDs: every
        // client computes the same one, outsiders can't.
        params.set("password", makeId("#vdopw"));
        // Video choices. videobitrate = what this link asks of the feeds it watches (viewer side);
        // maxvideobitrate = the cap on each stream this link sends. maxframerate falls back when a camera
        // cannot reach the rate (fps would fail instead).
        const String kbps(state.videoBitrateKbps);
        params.set("videobitrate", kbps);
        params.set("quality", state.resolution == 2 ? "4k" : (state.resolution == 1 ? "0" : "1"));
        params.set("scale", "100");  // defeat per-guest auto-downscale as the room fills
        params.set("maxvideobitrate", kbps);
        params.set("maxframerate", String(state.frameRate));

        // parse more params out of custom text; keys the choices above own are dropped
        static const StringArray ownedKeys { "quality", "q", "width", "w", "height", "h", "maxframerate", "mfr", "mfps",
                                             "fps", "framerate", "fr", "videobitrate", "bitrate", "vb",
                                             "maxvideobitrate", "maxbitrate", "mvb" };
        droppedExtra.clear();
        StringArray custrawparams;
        custrawparams.addTokens(state.extraParams, "&", "");
        for (auto & par : custrawparams) {
            auto trimmed = par.trim();
            auto key = trimmed.upToFirstOccurrenceOf("=", false, false).trim();
            if (key.isEmpty()) continue;
            if (ownedKeys.contains(key, true)) { droppedExtra.addIfNotAlreadyThere(key); continue; }
            String val;
            if (trimmed.containsChar('=')) {
                val = trimmed.fromFirstOccurrenceOf("=", false, false).trim();
            }
            params.set(key, val);
        }

        if (state.pushViewMode != SonobusAudioProcessor::VideoLinkInfo::ViewOnly) {
            // Stable push ID in room mode too: a deterministic identity survives rejoins, so OBS scene mappings and
            // director layouts never reshuffle.
            params.set("push", makeId(processor.getCurrentUsername(), state.screenShareMode));
        } else {
            // no video at all
            params.set("vd","0");
            params.set("as",""); // and auto-start
        }

        auto url = URL(baseurl).withParameters(params);

        return url;
    }
    
    SonobusAudioProcessor & processor;

public:
    // Called after rows were added or removed, so the owner can fit its box to the new height.
    std::function<void()> onRowsChanged;

private:
    TextButton   roomModeButton;
    TextButton   pushViewButton;
    ToggleButton directorButton;
    Label modeInfoLabel;
    Label roomInfoLabel;
    ToggleButton advancedButton;
    bool showAdvanced = false;

    TextEditor   customFieldEditor;
    Label customInfoLabel;
    ToggleButton showNamesButton;
    
    TextEditor   urlEditor;
    Label linkLabel;

    Label camscreenInfoLabel;
    TextButton   webcamButton;
    TextButton   screenshareButton;
    SonoChoiceButton pushViewModeButton;

    Label videoInfoLabel;
    SonoChoiceButton resolutionButton;
    SonoChoiceButton frameRateButton;
    SonoChoiceButton bitrateButton;
    Label uploadLabel;
    StringArray droppedExtra;
    int speakCount = 0;


    TextButton   copyLinkButton;
    TextButton   openLinkButton;
    TextButton   moreInfoButton;
    Label infoLabel;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VDONinjaView)
};
